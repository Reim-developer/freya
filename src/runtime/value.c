#include "freya/value.h"
#include "core/alloc.h"
#include "freya/ast.h"

#include "freya/gc.h"

#include <stdlib.h>
#include <string.h>

/* A void value is all zero bytes: kind FREYA_TYPE_VOID is 0 and
   every payload field is zero, so memset initializes void slots. */
_Static_assert(FREYA_TYPE_VOID == 0, "void kind must be zero");

/* Thread-local runtime state: each OS thread runs an isolated
   VM heap (see docs/reference/memory.md), so reference counts,
   pools, counters, and the cycle collector never cross threads.
   Values cross threads only as deep copies through channels. */
#if defined(_MSC_VER)
#define FREYA_TLS __declspec(thread)
#define FREYA_NOINLINE __declspec(noinline)
#else
#define FREYA_TLS __thread
#define FREYA_NOINLINE __attribute__((noinline))
#endif
static FREYA_TLS size_t live_objects;
static FREYA_TLS size_t total_allocations;
static FREYA_TLS size_t live_bytes;
static FREYA_TLS size_t memory_cap;
static FREYA_TLS FreyaMemoryCapHandler memory_cap_handler;
static FREYA_TLS void *memory_cap_userdata;
static FreyaArrayPoolHook pool_hook;

/* Iterative teardown worklist; see freya_value_release_slow.
   One frame per container level being torn down: the container
   value (its storage stays allocated until the frame is
   exhausted and pooled) and how many children remain to
   release, counted down so children release in reverse
   construction order exactly as the recursive walk did.
   Thread-local and retained across releases like the pools,
   so a warmed teardown allocates nothing; capacity grows to
   the deepest teardown this thread has run and is freed by
   freya_runtime_release_pools on worker exit. The worklist
   is runtime scratch, not program heap: it is not charged
   to the embedding memory cap (the collector stacks in gc.c
   are uncharged the same way), so a teardown already in
   progress can never be interrupted by a cap breach, and
   growing it fails only through freya_xrealloc, the fatal
   E1008 out-of-memory exit, never silently. */
typedef struct ReleaseFrame {
    FreyaValue value;
    size_t remaining;
} ReleaseFrame;
static FREYA_TLS ReleaseFrame *release_stack;
static FREYA_TLS size_t release_stack_count;
static FREYA_TLS size_t release_stack_capacity;

/* Iterative retain worklist; see freya_value_retain_slow.
   One frame per struct, tuple, or slotted-enum level being
   copied: the source value, the copy under construction (for
   an enum, the retained payload until the enum value itself
   is built from it), how many fields have been retained, and
   where the finished copy lands. The destination is named by
   frame index and field slot, never by pointer, because
   growing the worklist may move it: dest_frame is the index
   of the parent frame, or SIZE_MAX for the root result, and
   dest_slot is the field index in the parent copy, or
   SIZE_MAX for the parent enum frame's retained-payload
   slot. Thread-local, retained across retains, uncharged to
   the embedding memory cap, and freed by
   freya_runtime_release_pools exactly like the release
   worklist above, for the same reasons: a copy already in
   progress must complete, and growing the worklist fails
   only through freya_xrealloc, the fatal E1008
   out-of-memory exit, never silently. The copies themselves
   allocate through the ordinary charged heap paths. */
typedef struct RetainFrame {
    FreyaValue source;
    FreyaValue copy;
    size_t next;
    size_t dest_frame;
    size_t dest_slot;
    int entered;
} RetainFrame;
static FREYA_TLS RetainFrame *retain_stack;
static FREYA_TLS size_t retain_stack_count;
static FREYA_TLS size_t retain_stack_capacity;

void freya_value_set_pool_hook(FreyaArrayPoolHook hook) {
    pool_hook = hook;
}
void freya_runtime_set_memory_cap(size_t cap_bytes) {
    memory_cap = cap_bytes;
}
size_t freya_runtime_live_bytes(void) { return live_bytes; }
void freya_runtime_set_memory_cap_handler(FreyaMemoryCapHandler handler,
                                          void *userdata) {
    memory_cap_handler = handler;
    memory_cap_userdata = userdata;
}
/* Charges accounted heap bytes; exceeding the embedding cap
   transfers control to the handler, which must not return. */
static void charge_bytes(size_t bytes) {
    live_bytes += bytes;
    if (memory_cap != 0 && live_bytes > memory_cap) {
        if (memory_cap_handler != NULL) {
            memory_cap_handler(memory_cap_userdata);
        }
        fprintf(stderr,
                "freya: error[%s]: memory cap exceeded\n",
                freya_diag_code_name(
                    FREYA_DIAG_RUNTIME_RESOURCE));
        exit(2);
    }
}
static void discharge_bytes(size_t bytes) {
    live_bytes = bytes > live_bytes ? 0 : live_bytes - bytes;
}

static void *runtime_xmalloc(size_t size) {
    void *ptr;
    /* Charge before allocating: a cap breach transfers control
       away, and a block allocated first would leak unlinked. */
    charge_bytes(size == 0 ? 1 : size);
    ptr = malloc(size == 0 ? 1 : size);
    if (ptr == NULL) {
        freya_oom();
    }
    live_objects++;
    total_allocations++;
    return ptr;
}

void freya_runtime_reset_accounting(void) {
    live_bytes = 0;
}

static void *runtime_xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        freya_oom();
    }
    /* A grow is an allocation event for diagnostics, but the live
       object count does not change. */
    total_allocations++;
    return grown;
}

/* Geometric growth: at least needed, at least double current
   (with a small floor), so repeated appends are amortized O(1). */
static size_t grown_capacity(size_t current, size_t needed) {
    size_t capacity = current < 8 ? 8 : current;
    while (capacity < needed) {
        if (capacity > SIZE_MAX / 2) {
            freya_oom();
        }
        capacity *= 2;
    }
    return capacity;
}

/* Allocation pooling for the small, short-lived heap objects a
   churn loop creates and drops every iteration: enum payload
   slots, struct and tuple field arrays, array-like objects
   (arrays, maps, sets, iterator and generator state, cells,
   closures, dynamic values), and small strings. Freed storage goes
   to a bounded free list per size class and is reused by the
   next allocation of that class instead of returning to malloc;
   storage above the largest class, and overflow beyond a free
   list's bound, goes through malloc/free exactly as before.
   Retained memory is bounded by the class tables below: at most
   64 slot arrays of at most 16 values and 16 of each larger
   slot class to 256 values (the entries slab of a map past
   eight entries, a wide struct's fields), 32 array objects of
   at most 64 slots, and 64 strings of at most 128 bytes per
   class.
   Pools are thread-local like the rest of the runtime: each
   OS thread owns its heap, and no pooled storage crosses.

   Invariants every pool entry satisfies:
   - It holds no owned references. Elements and fields are
     released by the caller before pooling; stale slot copies
     may remain in the memory but are never read, and reuse
     memsets or overwrites every slot before it can be observed.
   - Header state is reinitialized on reuse: refcount, length,
     capacity, and the GC fields (color black, not buffered, no
     trial count). A pooled array is never in the collector's
     possible-roots buffer: the release path removes it first,
     and a collected white array was removed when the collector
     took its snapshot. No allocation runs inside a collection,
     so a pooled object is never handed out while the collector
     still walks the subgraph it came from.
   - live_objects counts only live objects: pooling decrements
     it and reuse increments it, so it returns to baseline when
     a program drops everything, pooled or not.
     total_allocations counts object allocations including pool
     reuse, so it measures allocation events, not malloc calls.
   One tradeoff is explicit: pooled storage is not returned to
   the allocator, so AddressSanitizer cannot poison it between
   owners. A use-after-release of a pooled object reads stale
   or reused contents instead of faulting under ASan; the
   ownership discipline and the live-object accounting are the
   guards, exactly as for the recycled JIT frame buffers. */

#define FREYA_POOL_SLOT_CLASSES 16
#define FREYA_POOL_SLOT_BOUND 64
static const size_t pool_slot_sizes[FREYA_POOL_SLOT_CLASSES] = {
    1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256
};

/* Free-list bound per slot class: the small classes churn
   deepest, and the large classes retain bounded memory. */
static size_t pool_slot_bound(int class_index) {
    return pool_slot_sizes[class_index] <= 16
               ? FREYA_POOL_SLOT_BOUND
               : 16;
}
static FREYA_TLS FreyaValue *pool_slots[FREYA_POOL_SLOT_CLASSES]
                                       [FREYA_POOL_SLOT_BOUND];
static FREYA_TLS size_t pool_slot_counts[FREYA_POOL_SLOT_CLASSES];

#define FREYA_POOL_ARRAY_CLASSES 5
#define FREYA_POOL_ARRAY_BOUND 32
static const size_t pool_array_sizes[FREYA_POOL_ARRAY_CLASSES] = {
    4, 8, 16, 32, 64
};
static FREYA_TLS FreyaArray *pool_arrays[FREYA_POOL_ARRAY_CLASSES]
                                        [FREYA_POOL_ARRAY_BOUND];
static FREYA_TLS size_t pool_array_counts[FREYA_POOL_ARRAY_CLASSES];

#define FREYA_POOL_STRING_CLASSES 4
#define FREYA_POOL_STRING_BOUND 64
static const size_t pool_string_sizes[FREYA_POOL_STRING_CLASSES] = {
    16, 32, 64, 128
};
static FREYA_TLS FreyaString *pool_strings[FREYA_POOL_STRING_CLASSES]
                                          [FREYA_POOL_STRING_BOUND];
static FREYA_TLS size_t pool_string_counts[FREYA_POOL_STRING_CLASSES];

/* Index of the smallest class that holds count, or -1 above the
   largest class. */
static int pool_class(const size_t *sizes, size_t classes, size_t count) {
    size_t i;
    for (i = 0; i < classes; i++) {
        if (count <= sizes[i]) {
            return (int)i;
        }
    }
    return -1;
}

/* Index of the class exactly equal to size, or -1. Freed storage
   pools only under its exact class, so a grown object whose
   capacity landed between classes returns to free. */
static int pool_exact_class(const size_t *sizes, size_t classes,
                            size_t size) {
    size_t i;
    for (i = 0; i < classes; i++) {
        if (size == sizes[i]) {
            return (int)i;
        }
    }
    return -1;
}

/* Slot storage for count values (enum payload, struct fields,
   tuple fields), uninitialized; the caller memsets or fills
   every slot. */
static FreyaValue *pool_alloc_slots(size_t count) {
    int class_index = pool_class(pool_slot_sizes,
                                 FREYA_POOL_SLOT_CLASSES, count);
    if (class_index >= 0 && pool_slot_counts[class_index] > 0) {
        live_objects++;
        total_allocations++;
        charge_bytes(pool_slot_sizes[class_index] * sizeof(FreyaValue));
        return pool_slots[class_index]
                         [--pool_slot_counts[class_index]];
    }
    if (class_index >= 0) {
        return (FreyaValue *)runtime_xmalloc(
            pool_slot_sizes[class_index] * sizeof(FreyaValue));
    }
    return (FreyaValue *)runtime_xmalloc(
        (count == 0 ? 1 : count) * sizeof(FreyaValue));
}

void freya_runtime_pool_slots(void *ptr, size_t count) {
    int class_index = pool_class(pool_slot_sizes,
                                 FREYA_POOL_SLOT_CLASSES, count);
    live_objects--;
    discharge_bytes((class_index >= 0 ? pool_slot_sizes[class_index]
                                      : (count == 0 ? 1 : count)) *
                    sizeof(FreyaValue));
    if (class_index >= 0 &&
        pool_slot_counts[class_index] <
            pool_slot_bound(class_index)) {
        pool_slots[class_index][pool_slot_counts[class_index]++] =
            (FreyaValue *)ptr;
    } else {
        free(ptr);
    }
}

static FreyaArray *pool_alloc_array(size_t capacity,
                                    size_t *capacity_out) {
    int class_index = pool_class(pool_array_sizes,
                                 FREYA_POOL_ARRAY_CLASSES, capacity);
    if (class_index >= 0 && pool_array_counts[class_index] > 0) {
        live_objects++;
        total_allocations++;
        charge_bytes(sizeof(FreyaArray) +
                     pool_array_sizes[class_index] * sizeof(FreyaValue));
        *capacity_out = pool_array_sizes[class_index];
        return pool_arrays[class_index]
                          [--pool_array_counts[class_index]];
    }
    if (class_index >= 0) {
        *capacity_out = pool_array_sizes[class_index];
        return (FreyaArray *)runtime_xmalloc(
            sizeof(FreyaArray) +
            pool_array_sizes[class_index] * sizeof(FreyaValue));
    }
    *capacity_out = capacity;
    return (FreyaArray *)runtime_xmalloc(
        sizeof(FreyaArray) + capacity * sizeof(FreyaValue));
}

void freya_runtime_pool_array(FreyaArray *array) {
    int class_index = pool_exact_class(pool_array_sizes,
                                       FREYA_POOL_ARRAY_CLASSES,
                                       array->capacity);
    live_objects--;
    discharge_bytes(sizeof(FreyaArray) +
                    array->capacity * sizeof(FreyaValue));
    if (pool_hook != NULL) {
        pool_hook(array);
    }
    if (class_index >= 0 &&
        pool_array_counts[class_index] < FREYA_POOL_ARRAY_BOUND) {
        /* Reset the header so no stale GC or length state can be
           observed if the pool is ever inspected; reuse rewrites
           every field regardless. */
        array->refcount = 0;
        array->length = 0;
        array->gc_trial = 0;
        array->gc_color = FREYA_GC_BLACK;
        array->gc_buffered = 0;
        pool_arrays[class_index][pool_array_counts[class_index]++] =
            array;
    } else {
        free(array);
    }
}

static FreyaString *pool_alloc_string(size_t length,
                                      size_t *capacity_out) {
    int class_index = pool_class(pool_string_sizes,
                                 FREYA_POOL_STRING_CLASSES, length);
    if (class_index >= 0 && pool_string_counts[class_index] > 0) {
        live_objects++;
        total_allocations++;
        charge_bytes(sizeof(FreyaString) +
                     pool_string_sizes[class_index] + 1);
        *capacity_out = pool_string_sizes[class_index];
        return pool_strings[class_index]
                           [--pool_string_counts[class_index]];
    }
    if (class_index >= 0) {
        *capacity_out = pool_string_sizes[class_index];
        return (FreyaString *)runtime_xmalloc(
            sizeof(FreyaString) + pool_string_sizes[class_index] + 1);
    }
    *capacity_out = length;
    return (FreyaString *)runtime_xmalloc(sizeof(FreyaString) +
                                          length + 1);
}

static void pool_free_string(FreyaString *string) {
    int class_index = pool_exact_class(pool_string_sizes,
                                       FREYA_POOL_STRING_CLASSES,
                                       string->capacity);
    live_objects--;
    discharge_bytes(sizeof(FreyaString) + string->capacity + 1);
    if (class_index >= 0 &&
        pool_string_counts[class_index] < FREYA_POOL_STRING_BOUND) {
        string->refcount = 0;
        string->length = 0;
        string->hash = 0;
        pool_strings[class_index][pool_string_counts[class_index]++] =
            string;
    } else {
        free(string);
    }
}

/* Capacity a transit block for length payload units must
   carry so the receiving thread's pool accepts it by exact
   class on release, or the exact length above the largest
   class, where release frees it. Mirrors the capacity
   pool_alloc_string and pool_alloc_array choose. */
size_t freya_value_string_capacity_for(size_t length) {
    int class_index = pool_class(pool_string_sizes,
                                 FREYA_POOL_STRING_CLASSES, length);
    return class_index >= 0 ? pool_string_sizes[class_index]
                            : length;
}

size_t freya_value_array_capacity_for(size_t length) {
    int class_index = pool_class(pool_array_sizes,
                                 FREYA_POOL_ARRAY_CLASSES, length);
    return class_index >= 0 ? pool_array_sizes[class_index]
                            : length;
}

/* Adopts a transit block as this thread's heap object; see
   the declaration in freya/value.h. The charge mirrors pool
   reuse of the same capacity, so release accounting (which
   discharges by capacity) balances exactly. */
FreyaValue freya_value_string_adopt(FreyaString *string) {
    FreyaValue value = freya_value_void();
    live_objects++;
    total_allocations++;
    charge_bytes(sizeof(FreyaString) + string->capacity + 1);
    value.kind = FREYA_TYPE_STRING;
    value.string = string;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_array_adopt(FreyaArray *array,
                                   FreyaTypeKind kind) {
    FreyaValue value = freya_value_void();
    live_objects++;
    total_allocations++;
    charge_bytes(sizeof(FreyaArray) +
                 array->capacity * sizeof(FreyaValue));
    value.kind = kind;
    value.array = array;
    freya_gc_on_allocation();
    return value;
}

/* Frees this thread's pooled storage. Worker threads call this
   before exiting so their pools do not leak with the thread;
   the main thread keeps its pools for the process lifetime. */
void freya_runtime_release_pools(void) {
    size_t class_index;
    size_t i;
    for (class_index = 0; class_index < FREYA_POOL_SLOT_CLASSES;
         class_index++) {
        for (i = 0; i < pool_slot_counts[class_index]; i++) {
            free(pool_slots[class_index][i]);
        }
        pool_slot_counts[class_index] = 0;
    }
    for (class_index = 0; class_index < FREYA_POOL_ARRAY_CLASSES;
         class_index++) {
        for (i = 0; i < pool_array_counts[class_index]; i++) {
            free(pool_arrays[class_index][i]);
        }
        pool_array_counts[class_index] = 0;
    }
    for (class_index = 0; class_index < FREYA_POOL_STRING_CLASSES;
         class_index++) {
        for (i = 0; i < pool_string_counts[class_index]; i++) {
            free(pool_strings[class_index][i]);
        }
        pool_string_counts[class_index] = 0;
    }
    free(release_stack);
    release_stack = NULL;
    release_stack_count = 0;
    release_stack_capacity = 0;
    free(retain_stack);
    retain_stack = NULL;
    retain_stack_count = 0;
    retain_stack_capacity = 0;
}

size_t freya_runtime_live_objects(void) {
    return live_objects;
}

size_t freya_runtime_total_allocations(void) {
    return total_allocations;
}

FreyaValue freya_value_string(const char *data, size_t length) {
    FreyaValue value = freya_value_void();
    size_t capacity;
    FreyaString *string = pool_alloc_string(length, &capacity);
    string->refcount = 1;
    string->length = length;
    string->capacity = capacity;
    string->hash = 0;
    memcpy(string->data, data, length);
    string->data[length] = '\0';
    value.kind = FREYA_TYPE_STRING;
    value.string = string;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_string_buffer(size_t length, char **data_out) {
    FreyaValue value = freya_value_void();
    size_t capacity;
    FreyaString *string = pool_alloc_string(length, &capacity);
    string->refcount = 1;
    string->length = length;
    string->capacity = capacity;
    string->hash = 0;
    string->data[length] = '\0';
    value.kind = FREYA_TYPE_STRING;
    value.string = string;
    *data_out = string->data;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_string_concat(const FreyaValue *left,
                                     const FreyaValue *right) {
    FreyaValue value = freya_value_void();
    size_t length = left->string->length + right->string->length;
    size_t capacity;
    FreyaString *string = pool_alloc_string(length, &capacity);
    string->refcount = 1;
    string->length = length;
    string->capacity = capacity;
    string->hash = 0;
    memcpy(string->data, left->string->data, left->string->length);
    memcpy(string->data + left->string->length, right->string->data,
           right->string->length);
    string->data[length] = '\0';
    value.kind = FREYA_TYPE_STRING;
    value.string = string;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_array_with_capacity(size_t length,
                                           size_t capacity) {
    FreyaValue value = freya_value_void();
    FreyaArray *array;
    if (capacity < length) {
        capacity = length;
    }
    array = pool_alloc_array(capacity, &capacity);
    array->refcount = 1;
    array->length = length;
    array->capacity = capacity;
    array->gc_trial = 0;
    array->gc_color = FREYA_GC_BLACK;
    array->gc_buffered = 0;
    /* Only the length slots are void; capacity slots past length
       are unspecified and every writer stores before it grows
       length, so zeroing them would be pure waste on the
       collection and split paths that reserve ahead. */
    memset(array->items, 0, length * sizeof *array->items);
    value.kind = FREYA_TYPE_ARRAY;
    value.array = array;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_array(size_t length) {
    return freya_value_array_with_capacity(length, length);
}

FreyaValue freya_value_array_raw(size_t length) {
    FreyaValue value = freya_value_void();
    size_t capacity;
    FreyaArray *array = pool_alloc_array(length, &capacity);
    array->refcount = 1;
    array->length = length;
    array->capacity = capacity;
    array->gc_trial = 0;
    array->gc_color = FREYA_GC_BLACK;
    array->gc_buffered = 0;
    value.kind = FREYA_TYPE_ARRAY;
    value.array = array;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_array_raw_tail(size_t length,
                                      size_t tail,
                                      FreyaValue **tail_out) {
    FreyaValue value = freya_value_void();
    size_t capacity;
    FreyaArray *array;
    *tail_out = NULL;
    if (tail > FREYA_ARRAY_TAIL_MAX) {
        tail = FREYA_ARRAY_TAIL_MAX;
    }
    array = pool_alloc_array(length + tail, &capacity);
    array->refcount = 1;
    array->length = length;
    array->capacity = capacity;
    array->gc_trial = 0;
    array->gc_color = FREYA_GC_BLACK;
    array->gc_buffered = 0;
    value.kind = FREYA_TYPE_ARRAY;
    value.array = array;
    if (tail > 0) {
        /* Capacity counts the usable slots and the fused
           tail together, as in freya_value_array_fused:
           the tail sits in the last tail slots, past the
           usable capacity growth and the inline push
           spare check would otherwise write into, and
           pool rounding only widens the usable region. */
        value.value_aux =
            FREYA_ARRAY_TAIL_TAG | (uint32_t)tail;
        *tail_out = array->items + (capacity - tail);
    }
    freya_gc_on_allocation();
    return value;
}

void freya_value_array_reserve(FreyaValue *value, size_t min_capacity) {
    FreyaArray *array = value->array;
    size_t tail = freya_value_array_tail_count(value);
    size_t usable = array->capacity - tail;
    size_t capacity;
    size_t total;
    uintptr_t old_tail;
    FreyaArray *grown;
    if (usable >= min_capacity) {
        return;
    }
    capacity = grown_capacity(usable, min_capacity);
    total = capacity + tail;
    old_tail = (uintptr_t)(array->items + usable);
    charge_bytes((total - array->capacity) * sizeof(FreyaValue));
    {
        uintptr_t from_address = (uintptr_t)array;
        grown = (FreyaArray *)runtime_xrealloc(
            array, sizeof *grown + total * sizeof(FreyaValue));
        /* Slots past length stay unspecified; see
           freya_value_array_with_capacity. */
        freya_gc_on_array_move(from_address, grown);
    }
    if (tail > 0) {
        /* The fused payload tail moves past the new usable
           capacity, and every fused element naming a slot
           in the old tail is repointed at the moved slot.
           The old tail range is named by address from
           before the reallocation, which may have moved
           the whole allocation: an element payload pointer
           still holds its old address until it is
           repointed here. Only a direct element can name
           a tail slot: an element moved out or promoted
           to a reference place materialized a private
           slot before it escaped the items, and a
           spine copy carries its own tail in its own
           allocation, never a slot of this one. */
        size_t i;
        memmove(grown->items + capacity,
                grown->items + usable,
                tail * sizeof *grown->items);
        for (i = 0; i < grown->length; i++) {
            FreyaValue *item = &grown->items[i];
            uintptr_t payload;
            if (!freya_value_enum_is_fused(item)) {
                continue;
            }
            payload = (uintptr_t)item->enum_payload;
            if (payload >= old_tail &&
                payload <
                    old_tail + tail * sizeof *grown->items) {
                item->enum_payload =
                    grown->items + capacity +
                    (payload - old_tail) /
                        sizeof *grown->items;
            }
        }
    }
    grown->capacity = total;
    value->array = grown;
}

FreyaValue freya_value_string_append(FreyaValue left, FreyaValue right) {
    size_t needed = left.string->length + right.string->length;
    if (left.string->refcount != 1) {
        FreyaValue joined = freya_value_string_concat(&left, &right);
        freya_value_release(left);
        freya_value_release(right);
        return joined;
    }
    if (left.string->capacity < needed) {
        size_t capacity =
            grown_capacity(left.string->capacity, needed);
        charge_bytes(capacity - left.string->capacity);
        left.string = (FreyaString *)runtime_xrealloc(
            left.string, sizeof *left.string + capacity + 1);
        left.string->capacity = capacity;
    }
    /* memmove keeps this correct even if right's bytes ever
       overlap left's buffer. */
    memmove(left.string->data + left.string->length, right.string->data,
            right.string->length);
    left.string->length = needed;
    left.string->hash = 0; /* the bytes changed in place */
    left.string->data[needed] = '\0';
    freya_value_release(right);
    return left;
}

FreyaValue freya_value_struct(const FreyaIrStructDecl *decl) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_STRUCT;
    value.struct_decl = decl;
    value.struct_fields = pool_alloc_slots(decl->fields.count);
    memset(value.struct_fields, 0,
           decl->fields.count * sizeof *value.struct_fields);
    freya_gc_on_allocation();
    return value;
}

static uint16_t fused_read_u16(const uint8_t *operands,
                               size_t offset) {
    return (uint16_t)(operands[offset] |
                      ((uint16_t)operands[offset + 1] << 8));
}

FreyaValue freya_value_struct_fused(
    const FreyaIrStructDecl *decl,
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count) {
    /* The compiler fuses at most 31 fields; a larger fused
       count in hostile bytecode is clamped so the tail
       allocation stays bounded, and descriptors past the
       clamp move as ordinary fields. */
    uint16_t fused = fused_read_u16(operands, (size_t)count * 2);
    FreyaValue value = freya_value_void();
    size_t fields = decl->fields.count;
    size_t i;
    size_t j;
    if (fused > 31) {
        fused = 31;
    }
    value.kind = FREYA_TYPE_STRUCT;
    value.value_aux = fused;
    value.struct_decl = decl;
    value.struct_fields = pool_alloc_slots(fields + fused);
    memset(value.struct_fields, 0,
           (fields + fused) * sizeof *value.struct_fields);
    /* Fill every field and tail slot before the allocation
       hook runs, so a collection the hook triggers sees the
       same fully formed value the unfused construction
       produced. */
    for (i = 0; i < count; i++) {
        uint16_t field = fused_read_u16(operands, i * 2);
        if (field < fields) {
            value.struct_fields[field] = values[i];
        }
    }
    for (i = 0; i < fused; i++) {
        const uint8_t *descriptor =
            operands + (size_t)count * 2 + 2 + i * 6;
        uint16_t position = fused_read_u16(descriptor, 0);
        uint16_t index = fused_read_u16(descriptor, 2);
        uint16_t variant = fused_read_u16(descriptor, 4);
        uint16_t field;
        FreyaValue fused_enum;
        if (position >= count || index >= enum_count ||
            variant >= enums[index]->variants.count) {
            continue;
        }
        for (j = 0; j < i; j++) {
            if (fused_read_u16(operands + (size_t)count * 2 +
                                   2 + j * 6,
                               0) == position) {
                break;
            }
        }
        if (j < i) {
            continue; /* repeated position: first wins */
        }
        field = fused_read_u16(operands, (size_t)position * 2);
        if (field >= fields) {
            continue;
        }
        value.struct_fields[fields + i] = values[position];
        fused_enum = freya_value_void();
        fused_enum.kind = FREYA_TYPE_ENUM;
        fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
        fused_enum.enum_decl = enums[index];
        fused_enum.enum_variant = variant;
        fused_enum.enum_payload = &value.struct_fields[fields + i];
        value.struct_fields[field] = fused_enum;
    }
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_tuple(size_t length) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_TUPLE;
    value.tuple_length = length;
    value.tuple_fields = pool_alloc_slots(length);
    memset(value.tuple_fields, 0,
           length * sizeof *value.tuple_fields);
    freya_gc_on_allocation();
    return value;
}

/* The slab header overlaying the first slot of a tuple
   or structure slab: how many siblings still name the
   slab, and the slab size in slots, which selects the
   pool class the storage returns to. The field slots
   follow the header slot, so every sibling's fields
   keep value alignment. */
typedef struct {
    size_t refcount;
    size_t slots;
} TupleSlab;

void freya_value_tuple_slab(size_t length, size_t count,
                            size_t tail,
                            FreyaValue *descriptors,
                            size_t descriptor_stride,
                            FreyaValue **fields_out,
                            FreyaValue **tail_out) {
    FreyaValue *storage;
    TupleSlab *slab;
    size_t i;
    *fields_out = NULL;
    *tail_out = NULL;
    if (count == 0) {
        return;
    }
    /* One slab for every tuple's fields, with the fused
       payload tail past them. The header count starts at
       the tuple count and each tuple records its slot
       distance back to the header in value_aux, so a
       tuple that moves out of its container - a pop, an
       index take, a sort swap followed by a drop of the
       array, a map remove - keeps the slab alive through
       its own release, tail included, and the last
       sibling pools it. A retained copy is an ordinary
       tuple with private storage, as the retain walk
       already builds. The descriptors land in strided
       slots - array items, or the key, element, or
       value slots of a cloned collection - and the slab
       follows them, never the container allocation. The
       field and tail slots stay uninitialized: the
       caller copies every field across and fuses every
       tail slot before any descriptor escapes, and the
       container is named by nothing else until then, so
       zeroing the slab first is pure waste on the clone
       and snapshot paths, as in freya_value_array_raw. */
    storage = pool_alloc_slots(1 + count * length + tail);
    slab = (TupleSlab *)storage;
    slab->refcount = count;
    slab->slots = 1 + count * length + tail;
    for (i = 0; i < count; i++) {
        FreyaValue tuple = freya_value_void();
        tuple.kind = FREYA_TYPE_TUPLE;
        tuple.value_aux = (uint32_t)(1 + i * length);
        tuple.tuple_length = length;
        tuple.tuple_fields = storage + 1 + i * length;
        descriptors[i * descriptor_stride] = tuple;
    }
    *fields_out = storage + 1;
    if (tail > 0) {
        *tail_out = storage + 1 + count * length;
    }
    freya_gc_on_allocation();
}

FreyaValue freya_value_tuple_array(size_t count, size_t length,
                                   size_t tail, size_t capacity,
                                   FreyaValue **fields_out,
                                   FreyaValue **tail_out) {
    FreyaValue result;
    *fields_out = NULL;
    *tail_out = NULL;
    if (count == 0) {
        return freya_value_array(0);
    }
    result = freya_value_array_with_capacity(count, capacity);
    freya_value_tuple_slab(length, count, tail,
                           result.array->items, 1,
                           fields_out, tail_out);
    return result;
}

void freya_value_struct_slab(
    const FreyaIrStructDecl *decl, size_t count,
    size_t tail, FreyaValue *descriptors,
    size_t descriptor_stride, FreyaValue **fields_out,
    FreyaValue **tail_out) {
    size_t fields = decl->fields.count;
    FreyaValue *storage;
    TupleSlab *slab;
    size_t i;
    *fields_out = NULL;
    *tail_out = NULL;
    if (count == 0) {
        return;
    }
    /* One slab for every structure's fields, with the
       fused payload tail past them, as in
       freya_value_tuple_array: the header count starts
       at the structure count and each structure records
       its slot distance back to the header under
       FREYA_STRUCT_SLAB_TAG, so a structure that moves
       out of its container keeps the slab alive through
       its own release, tail included, and the last
       sibling pools it. A retained copy is an ordinary
       structure with private storage and its own fused
       tail, as the retain walk already builds. The
       descriptors land in strided slots - array items,
       or the value slots of a cloned map - and the
       slab follows them, never the container
       allocation. The field and tail slots stay
       uninitialized for the caller to fill before any
       descriptor escapes, as in the tuple slab. */
    storage = pool_alloc_slots(1 + count * fields + tail);
    slab = (TupleSlab *)storage;
    slab->refcount = count;
    slab->slots = 1 + count * fields + tail;
    for (i = 0; i < count; i++) {
        FreyaValue structure = freya_value_void();
        structure.kind = FREYA_TYPE_STRUCT;
        structure.value_aux =
            FREYA_STRUCT_SLAB_TAG |
            (uint32_t)(1 + i * fields);
        structure.struct_decl = decl;
        structure.struct_fields = storage + 1 + i * fields;
        descriptors[i * descriptor_stride] = structure;
    }
    *fields_out = storage + 1;
    if (tail > 0) {
        *tail_out = storage + 1 + count * fields;
    }
    freya_gc_on_allocation();
}

FreyaValue freya_value_struct_array(
    const FreyaIrStructDecl *decl, size_t count,
    size_t tail, size_t capacity,
    FreyaValue **fields_out, FreyaValue **tail_out) {
    FreyaValue result;
    *fields_out = NULL;
    *tail_out = NULL;
    if (count == 0) {
        return freya_value_array(0);
    }
    result = freya_value_array_with_capacity(count, capacity);
    freya_value_struct_slab(decl, count, tail,
                            result.array->items, 1,
                            fields_out, tail_out);
    return result;
}

int freya_runtime_pool_tuple_storage(FreyaValue value) {
    TupleSlab *slab;
    if (value.value_aux == 0) {
        freya_runtime_pool_slots(value.tuple_fields,
                                 value.tuple_length);
        return 1;
    }
    slab = (TupleSlab *)(value.tuple_fields - value.value_aux);
    if (--slab->refcount != 0) {
        return 0;
    }
    freya_runtime_pool_slots(slab, slab->slots);
    return 1;
}

int freya_runtime_pool_struct_storage(FreyaValue value) {
    TupleSlab *slab;
    if ((value.value_aux & FREYA_STRUCT_SLAB_TAG) == 0) {
        freya_runtime_pool_slots(
            value.struct_fields,
            value.struct_decl->fields.count + value.value_aux);
        return 1;
    }
    slab = (TupleSlab *)(value.struct_fields -
                         (value.value_aux &
                          ~FREYA_STRUCT_SLAB_TAG));
    if (--slab->refcount != 0) {
        return 0;
    }
    freya_runtime_pool_slots(slab, slab->slots);
    return 1;
}

/* The fused count of a fused construction operand
   list, clamped to the thirty-one the compiler fuses at
   most, so a larger count in hostile bytecode keeps
   the tail allocation bounded and descriptors past
   the clamp move as ordinary values. */
static uint16_t fused_count_clamped(const uint8_t *operands) {
    uint16_t fused = fused_read_u16(operands, 0);
    return fused > 31 ? 31 : fused;
}

/* Lands every fused descriptor of one construction in
   a single pass over the operand list: the payload
   value moves into its tail slot and the destination
   field or element receives the fused enum pointing
   there. field_indexes is the count destination field
   indexes of a structure construction, or NULL when
   the destination is the stack position itself, a
   tuple element. A descriptor naming a position,
   enum, or variant out of range, or repeating an
   earlier position, is ignored: its tail slot stays
   void and its value moves as an ordinary field or
   element, exactly as freya_value_struct_fused treats
   it, so no fused enum points outside the allocation
   being built and no payload lands in two tail slots.
   A destination field out of range drops the
   descriptor and its value, as
   freya_value_struct_fused drops it. The caller fills
   every ordinary field first and runs the allocation
   hook only after this returns, so a collection the
   hook triggers sees the fully formed value. */
static void fused_apply(const uint8_t *operands,
                        uint16_t fused,
                        const FreyaIrEnumDecl *const *enums,
                        size_t enum_count, uint16_t count,
                        const FreyaValue *values,
                        FreyaValue *fields, size_t field_count,
                        FreyaValue *tail,
                        const uint8_t *field_indexes) {
    uint64_t seen = 0;
    uint16_t i;
    for (i = 0; i < fused; i++) {
        const uint8_t *descriptor = operands + 2 + (size_t)i * 6;
        uint16_t position = fused_read_u16(descriptor, 0);
        uint16_t index = fused_read_u16(descriptor, 2);
        uint16_t variant = fused_read_u16(descriptor, 4);
        size_t destination = position;
        FreyaValue fused_enum;
        tail[i] = freya_value_void();
        if (position >= count) {
            continue;
        }
        if (position < 64) {
            if (seen & (UINT64_C(1) << position)) {
                continue; /* repeated position: first wins */
            }
            seen |= UINT64_C(1) << position;
        } else {
            uint16_t j;
            for (j = 0; j < i; j++) {
                if (fused_read_u16(operands + 2 +
                                       (size_t)j * 6,
                                   0) == position) {
                    break;
                }
            }
            if (j < i) {
                continue;
            }
        }
        if (index >= enum_count ||
            variant >= enums[index]->variants.count) {
            continue;
        }
        if (field_indexes != NULL) {
            destination = fused_read_u16(
                field_indexes, (size_t)position * 2);
            if (destination >= field_count) {
                continue;
            }
        }
        tail[i] = values[position];
        fused_enum = freya_value_void();
        fused_enum.kind = FREYA_TYPE_ENUM;
        fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
        fused_enum.enum_decl = enums[index];
        fused_enum.enum_variant = variant;
        fused_enum.enum_payload = &tail[i];
        fields[destination] = fused_enum;
    }
}

FreyaValue freya_value_tuple_fused(
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count) {
    uint16_t fused = fused_count_clamped(operands);
    FreyaValue *storage =
        pool_alloc_slots(1 + (size_t)count + fused);
    TupleSlab *slab = (TupleSlab *)storage;
    FreyaValue tuple = freya_value_void();
    slab->refcount = 1;
    slab->slots = 1 + (size_t)count + fused;
    tuple.kind = FREYA_TYPE_TUPLE;
    tuple.value_aux = 1;
    tuple.tuple_length = count;
    tuple.tuple_fields = storage + 1;
    memcpy(tuple.tuple_fields, values,
           (size_t)count * sizeof *storage);
    fused_apply(operands, fused, enums, enum_count, count,
                values, tuple.tuple_fields, count,
                storage + 1 + count, NULL);
    freya_gc_on_allocation();
    return tuple;
}

FreyaValue freya_value_array_fused(
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count) {
    uint16_t fused = fused_count_clamped(operands);
    /* Capacity counts the usable slots and the fused tail
       together, so the pool class and the byte accounting
       name the whole allocation; the tail sits in the last
       fused slots, past the usable capacity growth and
       the inline push spare check would otherwise write
       into. The value records the tail count under its
       tag, and every copy of the value carries it. */
    FreyaValue result = freya_value_array_with_capacity(
        count, (size_t)count + fused);
    memcpy(result.array->items, values,
           (size_t)count * sizeof *result.array->items);
    fused_apply(operands, fused, enums, enum_count, count,
                values, result.array->items, count,
                result.array->items +
                    (result.array->capacity - fused),
                NULL);
    if (fused > 0) {
        result.value_aux = FREYA_ARRAY_TAIL_TAG | fused;
    }
    return result;
}

FreyaValue freya_value_enum_fused(
    const FreyaIrEnumDecl *decl, size_t variant,
    const FreyaIrStructDecl *struct_decl,
    const FreyaIrEnumDecl *const *enums, size_t enum_count,
    const FreyaValue *values, const uint8_t *operands,
    uint16_t count) {
    FreyaValue fused_enum = freya_value_void();
    fused_enum.kind = FREYA_TYPE_ENUM;
    fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
    fused_enum.enum_decl = decl;
    fused_enum.enum_variant = variant;
    if (struct_decl == NULL) {
        uint16_t fused = fused_count_clamped(operands);
        FreyaValue *storage =
            pool_alloc_slots(2 + (size_t)count + fused);
        TupleSlab *slab = (TupleSlab *)storage;
        FreyaValue tuple = freya_value_void();
        slab->refcount = 1;
        slab->slots = 2 + (size_t)count + fused;
        tuple.kind = FREYA_TYPE_TUPLE;
        tuple.value_aux = 2;
        tuple.tuple_length = count;
        tuple.tuple_fields = storage + 2;
        memcpy(tuple.tuple_fields, values,
               (size_t)count * sizeof *storage);
        fused_apply(operands, fused, enums, enum_count,
                    count, values, tuple.tuple_fields, count,
                    storage + 2 + count, NULL);
        storage[1] = tuple;
        fused_enum.enum_payload = storage + 1;
    } else {
        size_t fields = struct_decl->fields.count;
        uint16_t fused =
            fused_count_clamped(operands + (size_t)count * 2);
        FreyaValue *storage =
            pool_alloc_slots(fields + 1 + fused);
        FreyaValue structure = freya_value_void();
        uint16_t i;
        structure.kind = FREYA_TYPE_STRUCT;
        structure.value_aux = (uint32_t)(1 + fused);
        structure.struct_decl = struct_decl;
        structure.struct_fields = storage;
        memset(storage, 0, (fields + 1) * sizeof *storage);
        for (i = 0; i < count; i++) {
            uint16_t field =
                fused_read_u16(operands, (size_t)i * 2);
            if (field < fields) {
                storage[field] = values[i];
            }
        }
        fused_apply(operands + (size_t)count * 2, fused,
                    enums, enum_count, count, values, storage,
                    fields, storage + fields + 1, operands);
        storage[fields] = structure;
        fused_enum.enum_payload = storage + fields;
    }
    freya_gc_on_allocation();
    return fused_enum;
}

/* Canonical inline bits for a single-word payload, so a
   scalar payload whose upper word bytes a producer left
   unspecified (a boolean written as a dword by native code,
   say) still reconstructs exactly. A heap payload stores
   its object pointer, which is already canonical. */
static uint64_t enum_inline_bits(FreyaValue payload) {
    switch (payload.kind) {
    case FREYA_TYPE_VOID:
        return 0;
    case FREYA_TYPE_BOOLEAN:
        return payload.boolean_value != 0 ? 1 : 0;
    case FREYA_TYPE_I32:
        return (uint64_t)(int64_t)(int32_t)payload.integer_value;
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHARACTER:
        return (uint32_t)payload.integer_value;
    default:
        return payload.uint_value;
    }
}

FreyaValue freya_value_enum(const FreyaIrEnumDecl *decl, size_t variant,
                            FreyaValue payload) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_ENUM;
    value.enum_decl = decl;
    value.enum_variant = variant;
    if (freya_value_enum_payload_is_single_word(payload.kind)) {
        /* No slot, no allocation, no collector hook: the
           payload rides in the value, a SHARED form in the
           marker offset, and retain and release adjust
           only its refcount. JSON conversion builds every
           variant this way, so a document allocates no
           payload slots at all. */
        value.value_aux =
            (uint32_t)payload.kind + 1 +
            (freya_value_is_shared(&payload)
                 ? FREYA_ENUM_INLINE_SHARED
                 : 0);
        value.enum_inline_bits = enum_inline_bits(payload);
        return value;
    }
    value.enum_payload = pool_alloc_slots(1);
    *value.enum_payload = payload;
    freya_gc_on_allocation();
    return value;
}

void freya_value_enum_materialize_payload(FreyaValue *value) {
    FreyaValue payload;
    FreyaValue *slot;
    if (freya_value_enum_is_fused(value)) {
        /* Allocate before voiding the fused slot, so a
           collection the allocation hook triggers still
           sees the payload owned by that slot. The fused
           storage itself stays with the containing
           allocation - the structure field array tail, or
           the slab the payload now owns alone - and pools
           with it. */
        slot = pool_alloc_slots(1);
        *slot = *value->enum_payload;
        *value->enum_payload = freya_value_void();
        value->value_aux = 0;
        value->enum_payload = slot;
        freya_gc_on_allocation();
        return;
    }
    if (!freya_value_enum_is_inline(value)) {
        return;
    }
    payload = freya_value_enum_payload_borrowed(value);
    slot = pool_alloc_slots(1);
    *slot = payload;
    value->value_aux = 0;
    value->enum_payload = slot;
    freya_gc_on_allocation();
}

FreyaValue freya_value_heap(FreyaTypeKind kind, size_t length) {
    FreyaValue value = freya_value_array(length);
    value.kind = kind;
    return value;
}

/* Iterative retain. Copying a struct, tuple, or slotted enum
   used to recurse once per nesting level, so retaining a
   value nested 200,000 enums deep (a chain received over a
   channel, say) overflowed the C stack and segfaulted even
   though its teardown was already heap-bound. The copy now
   runs in bulk to a bounded depth and on the explicit
   retain_stack worklist past it, one frame per level
   there, and performs exactly the operations the recursive
   walk performed, in the same order: a struct or tuple copy
   allocates its field slots, copies them with one memcpy,
   and runs the allocation hook before any field is
   retained, then fields retain left to right, each subtree
   completing before the next field; a slotted enum retains
   its payload subtree first and only then builds the enum
   value, so a plain single-word payload in a materialized
   slot still inlines into the copy with no slot allocation,
   and a reference-promotion wrapper in the slot is still
   shared by the copy exactly as a reference field copy
   shares its place. Identity and sharing are unchanged:
   every struct, tuple, and slotted-enum level of the copy
   owns fresh storage (a bulk enumeration over a tuple
   or a structure fuses its payload slot into the
   payload field slab, and every other fused enum field
   retains into a private payload slot, never the tail),
   while a string or array-like child is shared with
   the source, its count
   incremented once per incoming edge. Struct, tuple, and
   enum values are trees by construction - a cycle can only
   close through a shared array-like object, whose retain
   is a count increment that never descends - so the walk
   needs no memo and cannot loop.

   Reentrancy: an allocation hook can run a collection, and
   the collector or the pool hook can in principle reach a
   retain of its own. A nested retain therefore works above
   a base offset into the same worklist and pops only its
   own frames, leaving the outer copy untouched below.
   Frames are reached by index, never by a pointer held
   across a push, because growing the worklist may move it.
   No Freya code runs during a retain, so nothing can
   observe the copy half-built: fields not yet retained
   still hold the memcpy'd source slots, exactly the state
   the recursive walk exposed to the same hooks. */

/* Whether retaining this value descends: struct, tuple, and
   slotted-enum copies allocate and walk their children.
   Everything else - scalars, strings, array-like objects,
   and inline enums, whose single-word payload retain is a
   count increment - completes in place. */
static int retain_descends(FreyaValue value) {
    return value.kind == FREYA_TYPE_STRUCT ||
           value.kind == FREYA_TYPE_TUPLE ||
           (value.kind == FREYA_TYPE_ENUM &&
            !freya_value_enum_is_inline(&value));
}

/* Retains a value that does not descend, with the full
   inline semantics. */
static FreyaValue retain_leaf(FreyaValue value) {
    if (value.kind == FREYA_TYPE_ENUM) {
        /* Inline enum: the copy shares the inline payload,
           so retaining it is retaining the payload, with no
           slot allocation. The payload is a single word, so
           its retain cannot descend. */
        (void)freya_value_retain(
            freya_value_enum_payload_borrowed(&value));
        return value;
    }
    return freya_value_retain(value);
}

static void retain_push_frame(FreyaValue source, size_t dest_frame,
                              size_t dest_slot) {
    RetainFrame *frame;
    if (retain_stack_count == retain_stack_capacity) {
        size_t capacity = retain_stack_capacity == 0
                              ? 64
                              : retain_stack_capacity * 2;
        if (capacity < retain_stack_capacity ||
            capacity > SIZE_MAX / sizeof *retain_stack) {
            freya_oom();
        }
        retain_stack_capacity = capacity;
        retain_stack = (RetainFrame *)freya_xrealloc(
            retain_stack, capacity * sizeof *retain_stack);
    }
    frame = &retain_stack[retain_stack_count++];
    frame->source = source;
    frame->copy = freya_value_void();
    frame->next = 0;
    frame->dest_frame = dest_frame;
    frame->dest_slot = dest_slot;
    frame->entered = 0;
}

/* The worklist copy below, entered directly only past
   the bulk depth bound: a descending field there keeps
   the heap-bound walk, so a hostile or deeply nested
   value never recurses on the C stack past the bound. */
static FreyaValue retain_worklist(FreyaValue value) {
    size_t base;
    FreyaValue result = freya_value_void();
    base = retain_stack_count;
    retain_push_frame(value, SIZE_MAX, SIZE_MAX);
    while (retain_stack_count > base) {
        size_t index = retain_stack_count - 1;
        RetainFrame *frame = &retain_stack[index];
        FreyaValue source = frame->source;
        if (!frame->entered) {
            frame->entered = 1;
            if (source.kind == FREYA_TYPE_ENUM) {
                /* Retain the slot contents as they stand,
                   before the enum value is built from them
                   at the end of this frame. */
                FreyaValue payload = *source.enum_payload;
                if (retain_descends(payload)) {
                    retain_push_frame(payload, index, SIZE_MAX);
                } else {
                    frame->copy = retain_leaf(payload);
                }
                continue;
            }
            /* Struct or tuple: copy the field slots with one
               memcpy instead of zeroing the fresh slots and
               retaining field by field: scalars ride along
               in the copy, and only heap fields need their
               retain. The slots are filled before the
               allocation hook runs, so a collection the hook
               triggers sees the same fully formed value the
               zero-then-fill order produced. The copy owns a
               plain field array with no fused tail and no
               slab: each fused enum field retains into a
               private payload slot below, and a slab
               payload copy owns its fields outright. */
            {
                size_t count = source.kind == FREYA_TYPE_TUPLE
                                   ? source.tuple_length
                                   : source.struct_decl->fields.count;
                const FreyaValue *fields =
                    source.kind == FREYA_TYPE_TUPLE
                        ? source.tuple_fields
                        : source.struct_fields;
                FreyaValue copy = source;
                copy.value_aux = 0;
                copy.struct_fields = pool_alloc_slots(count);
                memcpy(copy.struct_fields, fields,
                       count * sizeof *fields);
                frame->copy = copy;
                freya_gc_on_allocation();
            }
            continue;
        }
        if (source.kind != FREYA_TYPE_ENUM) {
            size_t count = source.kind == FREYA_TYPE_TUPLE
                               ? source.tuple_length
                               : source.struct_decl->fields.count;
            int pushed = 0;
            while (frame->next < count) {
                size_t slot = frame->next++;
                FreyaValue field = frame->copy.struct_fields[slot];
                if (field.kind < FREYA_TYPE_STRING) {
                    continue;
                }
                if (retain_descends(field)) {
                    retain_push_frame(field, index, slot);
                    pushed = 1;
                    break;
                }
                /* Re-fetch the frame: retain_leaf runs no
                   allocation, but the slot write must land in
                   the frame as it stands now, not through a
                   pointer taken before any push. */
                retain_stack[index].copy.struct_fields[slot] =
                    retain_leaf(field);
                frame = &retain_stack[index];
            }
            if (pushed) {
                continue;
            }
        }
        /* The frame is complete: build the enum value from
           its retained payload, then land the copy in its
           destination. The destination frame is below this
           one and cannot have moved since the last push. */
        {
            FreyaValue copy = frame->copy;
            size_t dest_frame = frame->dest_frame;
            size_t dest_slot = frame->dest_slot;
            if (source.kind == FREYA_TYPE_ENUM) {
                copy = freya_value_enum(source.enum_decl,
                                        source.enum_variant, copy);
            }
            retain_stack_count--;
            if (dest_frame == SIZE_MAX) {
                result = copy;
            } else if (dest_slot == SIZE_MAX) {
                retain_stack[dest_frame].copy = copy;
            } else {
                retain_stack[dest_frame]
                    .copy.struct_fields[dest_slot] = copy;
            }
        }
    }
    return result;
}

/* Test/diagnostic counter, never shown in program output:
   fields and payloads the bulk retain below copied inline
   instead of through a worklist frame, on this thread. It
   lets a regression bound the bulk copy of a shape without
   measuring time, as the bulk release counter bounds
   teardown. */
static FREYA_TLS size_t bulk_retain_items;

size_t freya_runtime_bulk_retain_items(void) {
    return bulk_retain_items;
}

/* The recursion bound of the bulk retain below, mirroring
   the bulk teardown bound: deep enough for an enumeration
   over a tuple, a structure holding an enumeration over a
   structure, and a wide map value, shallow enough that a
   hostile or deeply nested value continues on the
   worklist instead of the C stack. */
#define RETAIN_BULK_DEPTH 4

/* Copies one descending value in a single depth-first
   pass in exactly the worklist's order, with no frame per
   level: a structure or tuple allocates its field slots,
   copies them with one memcpy, and runs the allocation
   hook before any field is retained, then fields retain
   left to right, each subtree completing before the next
   field; a slotted enumeration retains its payload
   subtree first and only then builds the enum value, so
   a plain single-word payload in a materialized slot
   still inlines into the copy with no slot allocation,
   and a reference wrapper in the slot is still shared by
   the copy. An enumeration over a tuple or a structure
   retains into the one slab allocation below instead of
   a private slot behind a private field array, a
   structure copy fuses its wider-payload enumeration
   fields into its own field array tail, as fused
   construction does, the wide map get above all, and
   a tuple copy fuses its range and nested-enumeration
   fields into the tail of its slab allocation.
   Identity and sharing match the worklist copy: every
   level owns fresh storage, a slab payload copy owns
   its fields, and a string or array-like child is
   shared, its count
   incremented once per incoming edge. A descending field
   past the depth bound takes the worklist directly at
   its turn, so the copy order is the worklist's child
   for child however deep the value nests, and the
   allocation points match it except for the payload
   slot the slab absorbs. No Freya code runs during the
   copy, and the source owner keeps every field live
   until its retain lands, exactly as the worklist copy
   exposes it to the same hooks. */
static FreyaValue retain_bulk(FreyaValue value, int depth);

/* Whether a structure field retains into the copy's
   fused tail: a slotted enumeration whose payload is
   wider than one word - a structure, tuple, nested
   enumeration, or range - so the tail slot holds the
   retained payload exactly as fused construction
   holds the moved payload. A single-word payload in a
   materialized slot still inlines into the copy with
   no slot at all, and a reference wrapper in the slot
   is still shared through a private slot, exactly as
   the unfused enumeration copy shared it. */
static inline int retain_fused_candidate(FreyaValue field) {
    FreyaTypeKind payload;
    if (field.kind != FREYA_TYPE_ENUM ||
        freya_value_enum_is_inline(&field)) {
        return 0;
    }
    payload = field.enum_payload->kind;
    return payload == FREYA_TYPE_STRUCT ||
           payload == FREYA_TYPE_TUPLE ||
           payload == FREYA_TYPE_ENUM ||
           payload == FREYA_TYPE_RANGE;
}

/* Retains a slotted enumeration whose payload is a tuple
   into one slab allocation, outlined from retain_bulk so
   the plain structure and tuple copy there stays small. */
static FREYA_NOINLINE FreyaValue
retain_enum_tuple_slab(FreyaValue value, FreyaValue payload,
                       int depth) {
    size_t i;
    /* The enumeration slot and the tuple fields
       share one slab allocation - header, payload
       slot, fields - instead of a private slot
       behind a private field array, the mixed
       enumeration array clone above all. The
       tuple names the slab header two slots back
       in value_aux exactly as a slab tuple names
       its array slab, and the header count is the
       one tuple owner: releasing the enumeration
       releases the payload tuple, whose release
       pools the whole slab, slot included, and
       the fused marker keeps every release, the
       collector, and value_or from pooling the
       slot separately, exactly as a structure
       tail slot is never pooled separately. A
       payload moved out of the enumeration - a
       pattern binding, value_or - carries the
       slab with it and pools it at its own
       release, and materializing the enumeration
       copies the tuple value into a private slot
       and voids the slab slot, leaving the slab
       to the tuple, so no path pools the slab
       under a live slot or leaks it. The fields
       copy across before the allocation hook and
       retain left to right at the depth the
       unfused tuple copy retained them, the
       enumeration level spending one level as
       before. A range or nested-enumeration field
       fuses its payload slot into the slab tail
       past the fields, at most thirty-one, exactly
       as a retained tuple copy fuses it below:
       the slab pools whole at the tuple release,
       tail included, and the fused marker keeps
       the field release from pooling its slot. */
    size_t fields = payload.tuple_length;
    size_t fused = 0;
    size_t fused_index = 0;
    FreyaValue *storage;
    TupleSlab *slab;
    FreyaValue tuple = freya_value_void();
    FreyaValue fused_enum = freya_value_void();
    for (i = 0; i < fields && fused < 31; i++) {
        if (freya_value_enum_tail_candidate(
                &payload.tuple_fields[i])) {
            fused++;
        }
    }
    storage = pool_alloc_slots(2 + fields + fused);
    slab = (TupleSlab *)storage;
    slab->refcount = 1;
    slab->slots = 2 + fields + fused;
    tuple.kind = FREYA_TYPE_TUPLE;
    tuple.value_aux = 2;
    tuple.tuple_length = fields;
    tuple.tuple_fields = storage + 2;
    memcpy(tuple.tuple_fields, payload.tuple_fields,
           fields * sizeof *storage);
    for (i = 0; i < fields && fused_index < fused; i++) {
        FreyaValue field = payload.tuple_fields[i];
        FreyaValue tail_enum;
        if (!freya_value_enum_tail_candidate(&field)) {
            continue;
        }
        storage[2 + fields + fused_index] =
            *field.enum_payload;
        tail_enum = freya_value_void();
        tail_enum.kind = FREYA_TYPE_ENUM;
        tail_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
        tail_enum.enum_decl = field.enum_decl;
        tail_enum.enum_variant = field.enum_variant;
        tail_enum.enum_payload =
            &storage[2 + fields + fused_index];
        tuple.tuple_fields[i] = tail_enum;
        fused_index++;
    }
    fused_index = 0;
    storage[1] = tuple;
    freya_gc_on_allocation();
    bulk_retain_items += fields;
    for (i = 0; i < fields; i++) {
        FreyaValue field = tuple.tuple_fields[i];
        if (field.kind < FREYA_TYPE_STRING) {
            continue;
        }
        if (fused_index < fused &&
            freya_value_enum_is_fused(&field) &&
            field.enum_payload ==
                &storage[2 + fields + fused_index]) {
            FreyaValue *tail =
                &storage[2 + fields + fused_index];
            FreyaValue tail_payload = *tail;
            bulk_retain_items++;
            if (!retain_descends(tail_payload)) {
                *tail = retain_leaf(tail_payload);
            } else if (depth >= 3) {
                *tail =
                    retain_bulk(tail_payload, depth - 3);
            } else {
                *tail = retain_worklist(tail_payload);
            }
            fused_index++;
            continue;
        }
        if (!retain_descends(field)) {
            tuple.tuple_fields[i] =
                retain_leaf(field);
        } else if (depth >= 2) {
            tuple.tuple_fields[i] =
                retain_bulk(field, depth - 2);
        } else {
            tuple.tuple_fields[i] =
                retain_worklist(field);
        }
    }
    fused_enum.kind = FREYA_TYPE_ENUM;
    fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
    fused_enum.enum_decl = value.enum_decl;
    fused_enum.enum_variant = value.enum_variant;
    fused_enum.enum_payload = storage + 1;
    return fused_enum;
}

/* Retains a slotted enumeration whose payload is a
   structure into one slab allocation, outlined from
   retain_bulk like the tuple slab above: the mixed
   enumeration array clone and the wide map get
   enumeration field above all. No header is needed:
   the fields lead and the payload slot sits in the
   one-slot fused tail the structure records in
   value_aux, so every structure release - bulk, frame
   walk, collector - pools the whole slab exactly as
   it pools a fused tail, slot included, and the fused
   marker keeps the enumeration release, the collector,
   and value_or from pooling the slot separately. The
   slab structure carries no fused field of its own:
   each fused field of the source retains into its own
   slab or private slot below, never the tail. A
   structure moved out of the enumeration - a pattern
   binding, value_or - carries the slab with it and
   pools it at its own release, and materializing the
   enumeration copies the structure value into a
   private slot and voids the tail slot, leaving the
   slab to the structure, so no path pools the slab
   under a live slot or leaks it. The fields copy
   across before the allocation hook and retain left
   to right at the depth the unfused structure copy
   retained them, the enumeration level spending one
   level as before. */
static FREYA_NOINLINE FreyaValue
retain_enum_struct_slab(FreyaValue value,
                        FreyaValue payload, int depth) {
    size_t i;
    size_t fields = payload.struct_decl->fields.count;
    FreyaValue *storage = pool_alloc_slots(fields + 1);
    FreyaValue copy = payload;
    FreyaValue fused_enum = freya_value_void();
    copy.value_aux = 1;
    copy.struct_fields = storage;
    memcpy(storage, payload.struct_fields,
           fields * sizeof *storage);
    storage[fields] = copy;
    freya_gc_on_allocation();
    bulk_retain_items += fields;
    for (i = 0; i < fields; i++) {
        FreyaValue field = storage[i];
        if (field.kind < FREYA_TYPE_STRING) {
            continue;
        }
        if (!retain_descends(field)) {
            storage[i] = retain_leaf(field);
        } else if (depth >= 2) {
            storage[i] = retain_bulk(field, depth - 2);
        } else {
            storage[i] = retain_worklist(field);
        }
    }
    fused_enum.kind = FREYA_TYPE_ENUM;
    fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
    fused_enum.enum_decl = value.enum_decl;
    fused_enum.enum_variant = value.enum_variant;
    fused_enum.enum_payload = storage + fields;
    return fused_enum;
}

static FreyaValue retain_bulk(FreyaValue value, int depth) {
    size_t count;
    size_t i;
    const FreyaValue *fields;
    FreyaValue copy;
    size_t fused = 0;
    size_t fused_index = 0;
    if (value.kind == FREYA_TYPE_ENUM) {
        FreyaValue payload = *value.enum_payload;
        FreyaValue retained;
        bulk_retain_items++;
        if (payload.kind == FREYA_TYPE_TUPLE) {
            return retain_enum_tuple_slab(value, payload,
                                          depth);
        }
        if (payload.kind == FREYA_TYPE_STRUCT) {
            return retain_enum_struct_slab(value, payload,
                                           depth);
        }
        if (!retain_descends(payload)) {
            retained = retain_leaf(payload);
        } else if (depth > 0) {
            retained = retain_bulk(payload, depth - 1);
        } else {
            retained = retain_worklist(payload);
        }
        return freya_value_enum(value.enum_decl,
                                value.enum_variant, retained);
    }
    count = value.kind == FREYA_TYPE_TUPLE
                ? value.tuple_length
                : value.struct_decl->fields.count;
    fields = value.kind == FREYA_TYPE_TUPLE
                 ? value.tuple_fields
                 : value.struct_fields;
    /* The fused tail holds at most the thirty-one slots
       fused construction fuses; a candidate field past
       the cap retains into its slab or private slot at
       its turn. A structure fuses every wider-payload
       enumeration field; a tuple fuses only the range
       and nested-enumeration fields, whose payloads
       have no field allocation for a slab to absorb
       the slot into. */
    for (i = 0; i < count && fused < 31; i++) {
        if (value.kind == FREYA_TYPE_STRUCT
                ? retain_fused_candidate(fields[i])
                : freya_value_enum_tail_candidate(
                      &fields[i])) {
            fused++;
        }
    }
    copy = value;
    if (value.kind == FREYA_TYPE_TUPLE && fused > 0) {
        /* The tuple copy is a slab tuple with a fused
           tail: header, fields, tail slots in one
           allocation, the header count the one tuple
           owner and value_aux the one-slot distance
           back to it, so every tuple release and the
           collector pool the whole slab, tail
           included, and the fused marker keeps each
           field release from pooling its tail slot.
           A field moved out materializes a private
           slot before it escapes, as a structure tail
           field does. */
        FreyaValue *storage =
            pool_alloc_slots(1 + count + fused);
        TupleSlab *slab = (TupleSlab *)storage;
        slab->refcount = 1;
        slab->slots = 1 + count + fused;
        copy.value_aux = 1;
        copy.tuple_fields = storage + 1;
    } else {
        copy.value_aux =
            value.kind == FREYA_TYPE_STRUCT
                ? (uint32_t)fused
                : 0;
        copy.struct_fields =
            pool_alloc_slots(count + fused);
    }
    memcpy(copy.struct_fields, fields, count * sizeof *fields);
    /* Fill every tail slot and point its field at it
       before the allocation hook runs, so a collection
       the hook triggers sees the same fully formed
       value the unfused copy exposed: the tail holds
       the source payload, borrowed until its retain
       lands at the field's turn below. */
    for (i = 0; i < count && fused_index < fused; i++) {
        FreyaValue field = fields[i];
        FreyaValue fused_enum;
        if (value.kind == FREYA_TYPE_STRUCT
                ? !retain_fused_candidate(field)
                : !freya_value_enum_tail_candidate(&field)) {
            continue;
        }
        copy.struct_fields[count + fused_index] =
            *field.enum_payload;
        fused_enum = freya_value_void();
        fused_enum.kind = FREYA_TYPE_ENUM;
        fused_enum.value_aux = FREYA_ENUM_FUSED_PAYLOAD;
        fused_enum.enum_decl = field.enum_decl;
        fused_enum.enum_variant = field.enum_variant;
        fused_enum.enum_payload =
            &copy.struct_fields[count + fused_index];
        copy.struct_fields[i] = fused_enum;
        fused_index++;
    }
    fused_index = 0;
    freya_gc_on_allocation();
    bulk_retain_items += count;
    for (i = 0; i < count; i++) {
        FreyaValue field = copy.struct_fields[i];
        if (field.kind < FREYA_TYPE_STRING) {
            continue;
        }
        if (fused_index < fused &&
            freya_value_enum_is_fused(&field) &&
            field.enum_payload ==
                &copy.struct_fields[count + fused_index]) {
            /* The tail slot holds the source payload;
               retain it at the depth the unfused
               enumeration copy retained it, the
               container and enumeration levels each
               spending one level as before, and land
               the retained payload in the tail. The
               tail slot pointer, not the candidate
               test or the fused marker alone, names
               the tail fields: a tuple field over a
               structure payload carries the marker
               for its own slab and still retains
               into a fresh slab here. */
            FreyaValue *tail =
                &copy.struct_fields[count + fused_index];
            FreyaValue payload = *tail;
            bulk_retain_items++;
            if (!retain_descends(payload)) {
                *tail = retain_leaf(payload);
            } else if (depth >= 2) {
                *tail = retain_bulk(payload, depth - 2);
            } else {
                *tail = retain_worklist(payload);
            }
            fused_index++;
            continue;
        }
        if (!retain_descends(field)) {
            copy.struct_fields[i] = retain_leaf(field);
        } else if (depth > 0) {
            copy.struct_fields[i] =
                retain_bulk(field, depth - 1);
        } else {
            copy.struct_fields[i] = retain_worklist(field);
        }
    }
    return copy;
}

FreyaValue freya_value_retain_slow(FreyaValue value) {
    if (!retain_descends(value)) {
        return retain_leaf(value);
    }
    return retain_bulk(value, RETAIN_BULK_DEPTH);
}

/* Iterative teardown. Releasing a container used to recurse
   once per nesting level, so dropping a chain built in a loop
   (a linked structure 200,000 nodes deep, say) overflowed the
   C stack and segfaulted even though construction, iteration,
   and every other walk over the chain were heap-bound. The
   walk now runs on the explicit release_stack worklist: one
   frame per container level, children released in reverse
   construction order, storage pooled only after every child
   has released, and a suspended generator or future extracted
   to the finalizer queue at the exact point the recursive
   walk reached it, so queued finalizers still drain newest
   first and channel and join-handle disposal still runs from
   the pool hook after the children, with the items readable.

   Reentrancy: releasing a child whose count stays above zero
   buffers it as a possible cycle root, and that can run a
   collection synchronously; the collector releasing a
   non-garbage child re-enters freya_value_release_slow, and
   the pool hook disposing a channel or join handle releases
   native state that can do the same in principle. A nested
   teardown therefore works above a base offset into the same
   worklist and pops only its own frames, leaving the outer
   frames untouched below. Frames are reached by index, never
   by a pointer held across a push, because growing the
   worklist may move it. No Freya code runs during teardown
   (finalizers only enqueue here and drain at VM safe
   points), so nothing can observe a half-torn-down container
   or resurrect one: a container whose count reached zero has
   no live edge back to it, and struct, tuple, and enum
   storage is owned exclusively by the value being released.
   Shared identity and cycles keep the reference-count
   semantics they had: a shared child decrements once per
   incoming edge and is torn down only at zero, and a cycle
   member never reaches zero here at all, so the cycle
   collector reclaims it exactly as before. */

static void release_push_frame(FreyaValue value, size_t remaining) {
    if (release_stack_count == release_stack_capacity) {
        size_t capacity = release_stack_capacity == 0
                              ? 64
                              : release_stack_capacity * 2;
        if (capacity < release_stack_capacity ||
            capacity > SIZE_MAX / sizeof *release_stack) {
            freya_oom();
        }
        release_stack_capacity = capacity;
        release_stack = (ReleaseFrame *)freya_xrealloc(
            release_stack, capacity * sizeof *release_stack);
    }
    release_stack[release_stack_count].value = value;
    release_stack[release_stack_count].remaining = remaining;
    release_stack_count++;
}

/* Releases a child inline when the release finishes here:
   a scalar owns nothing, a string decrements and pools at
   zero, an array-like child decrements and stays alive
   through another owner, and an inline enum releases its
   single-word payload the same way. Returns 0 with the
   child untouched when the release must descend - a
   struct, tuple, or slotted enum, or a heap object whose
   count would reach zero and begin its own teardown.
   The check runs at release time, never as a pre-scan: a
   collection an earlier field's decrement triggers can
   drop a later field's object to its last owner, and that
   field then takes the frame path like any other. */
static inline int release_leaf_child(FreyaValue value) {
    if (value.kind < FREYA_TYPE_STRING ||
        value.kind == FREYA_TYPE_RANGE ||
        value.kind == FREYA_TYPE_PTR) {
        return 1;
    }
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount < FREYA_REFCOUNT_IMMORTAL &&
            --value.string->refcount == 0) {
            pool_free_string(value.string);
        }
        return 1;
    }
    if (freya_value_is_array_like(value.kind)) {
        if (value.array->refcount >= FREYA_REFCOUNT_IMMORTAL) {
            return 1;
        }
        if (value.array->refcount <= 1) {
            return 0;
        }
        value.array->refcount--;
        freya_gc_on_array_decrement(value.array);
        return 1;
    }
    if (value.kind == FREYA_TYPE_ENUM &&
        freya_value_enum_is_inline(&value)) {
        return release_leaf_child(
            freya_value_enum_payload_borrowed(&value));
    }
    return 0;
}

/* Whether releasing this value finishes with no reentrancy
   at all: a scalar owns nothing and a string only
   decrements and pools, and an inline enum over either
   does the same. An array-like child is excluded even
   when another owner keeps it alive, because its
   decrement buffers it as a possible cycle root and can
   run a collection, which could drop a later sibling to
   its last owner; the bulk walk below therefore never
   pre-scans a shape whose release could change under it. */
static inline int release_bulk_leaf(FreyaValue value) {
    if (value.kind <= FREYA_TYPE_STRING ||
        value.kind == FREYA_TYPE_RANGE ||
        value.kind == FREYA_TYPE_PTR) {
        return 1;
    }
    if (value.kind == FREYA_TYPE_ENUM &&
        freya_value_enum_is_inline(&value)) {
        FreyaValue payload =
            freya_value_enum_payload_borrowed(&value);
        return payload.kind <= FREYA_TYPE_STRING ||
               payload.kind == FREYA_TYPE_PTR;
    }
    return 0;
}

static inline void release_bulk_leaf_value(FreyaValue value) {
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount < FREYA_REFCOUNT_IMMORTAL &&
            --value.string->refcount == 0) {
            pool_free_string(value.string);
        }
        return;
    }
    if (value.kind == FREYA_TYPE_ENUM) {
        release_bulk_leaf_value(
            freya_value_enum_payload_borrowed(&value));
    }
}

/* The recursion bound of the bulk attempt below: deep
   enough for a container of containers of structures,
   shallow enough that a hostile or deeply nested value
   continues on the worklist instead of the C stack. */
#define RELEASE_BULK_DEPTH 4

/* Whether a nested bare array, map, or set may descend
   in the bulk attempt. The conditions are the frame
   walk's own points, each checked at the container's
   turn: the bare form only (a SHARED
   shell aliases its backing and is never bulk),
   a count of one (the edge being released is the last
   owner, so the decrement buffers no cycle root and a
   second edge naming the same object, a cycle back into
   it included, keeps the count above one and falls back),
   black or purple (a buffered possible root - the inner
   array whose local dropped after the push into its
   parent - is removed from the roots buffer by the same
   free hook the frame walk runs when it begins the
   container, at the same point; a gray or white object
   belongs to a collector subgraph and falls back), and
   no pointer first item (the pool hook that disposes a
   channel or join handle by that shape then cannot fire
   mid-walk, so pooling the container re-enters nothing).
   Every other array-like kind - a function, iterator,
   cell, dynamic value, future, task, channel, join
   handle, callback, or reference - is never bulk, so its
   cycle-root buffering, finalizer extraction, and native
   disposal keep their exact frame-walk points. */
static inline int release_bulk_bare_container(
    FreyaValue value) {
    return (value.kind == FREYA_TYPE_ARRAY ||
            value.kind == FREYA_TYPE_MAP ||
            value.kind == FREYA_TYPE_SET) &&
           (value.value_aux == 0 ||
            freya_value_array_tail_count(&value) > 0) &&
           value.array->refcount == 1 &&
           (value.array->gc_color == FREYA_GC_BLACK ||
            value.array->gc_color == FREYA_GC_PURPLE) &&
           !(value.array->length >= 2 &&
             value.array->items[0].kind == FREYA_TYPE_PTR);
}

/* Pools tuple field storage inline, as
   freya_runtime_pool_tuple_storage does, without the call
   on the bulk path: an ordinary tuple pools its field
   array, a slab tuple drops the slab count and only the
   last sibling pools the slab. */
static inline void release_pool_tuple_inline(FreyaValue value) {
    TupleSlab *slab;
    if (value.value_aux == 0) {
        freya_runtime_pool_slots(value.tuple_fields,
                                 value.tuple_length);
        return;
    }
    slab = (TupleSlab *)(value.tuple_fields - value.value_aux);
    if (--slab->refcount == 0) {
        freya_runtime_pool_slots(slab, slab->slots);
    }
}

/* Pools structure field storage inline, as
   freya_runtime_pool_struct_storage does, without the
   call on the bulk path: an ordinary structure pools
   its field array and fused tail together, a slab
   structure drops the slab count and only the last
   sibling pools the slab. */
static inline void release_pool_struct_inline(FreyaValue value) {
    TupleSlab *slab;
    if ((value.value_aux & FREYA_STRUCT_SLAB_TAG) == 0) {
        freya_runtime_pool_slots(
            value.struct_fields,
            value.struct_decl->fields.count + value.value_aux);
        return;
    }
    slab = (TupleSlab *)(value.struct_fields -
                         (value.value_aux &
                          ~FREYA_STRUCT_SLAB_TAG));
    if (--slab->refcount == 0) {
        freya_runtime_pool_slots(slab, slab->slots);
    }
}

/* Releases a structure or tuple whose fields are all bulk
   leaves - the map value, the array element - in two
   flat loops with no recursion, fields in reverse and
   storage pooled after them, exactly as the frame walk
   released it. Returns 0 untouched when a field is not a
   bulk leaf, for the bulk attempt. */
static inline int release_bulk_fields_leaf(FreyaValue value) {
    size_t count;
    const FreyaValue *fields;
    size_t i;
    if (value.kind == FREYA_TYPE_STRUCT) {
        count = value.struct_decl->fields.count;
        fields = value.struct_fields;
    } else {
        count = value.tuple_length;
        fields = value.tuple_fields;
    }
    for (i = 0; i < count; i++) {
        if (!release_bulk_leaf(fields[i])) {
            return 0;
        }
    }
    i = count;
    while (i > 0) {
        i--;
        release_bulk_leaf_value(fields[i]);
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        release_pool_struct_inline(value);
    } else {
        release_pool_tuple_inline(value);
    }
    return 1;
}

/* Releases the common leaf shapes without a call into the
   bulk attempt: a bulk leaf, a structure or tuple of bulk
   leaves, or a slotted enumeration over either, counting
   the children released in bulk_count. Returns 0
   untouched for any other shape, the nested container
   and the inline enumeration above all, for the attempt. */
static inline int release_bulk_fast(FreyaValue value,
                                    size_t *bulk_count) {
    FreyaValue payload;
    *bulk_count = 0;
    if (release_bulk_leaf(value)) {
        release_bulk_leaf_value(value);
        return 1;
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        if (!release_bulk_fields_leaf(value)) {
            return 0;
        }
        *bulk_count = value.struct_decl->fields.count;
        return 1;
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        if (!release_bulk_fields_leaf(value)) {
            return 0;
        }
        *bulk_count = value.tuple_length;
        return 1;
    }
    if (value.kind != FREYA_TYPE_ENUM ||
        freya_value_enum_is_inline(&value)) {
        return 0;
    }
    payload = *value.enum_payload;
    if (release_bulk_leaf(payload)) {
        release_bulk_leaf_value(payload);
        *bulk_count = 1;
    } else if (payload.kind == FREYA_TYPE_STRUCT &&
               release_bulk_fields_leaf(payload)) {
        *bulk_count = payload.struct_decl->fields.count + 1;
    } else if (payload.kind == FREYA_TYPE_TUPLE &&
               release_bulk_fields_leaf(payload)) {
        *bulk_count = payload.tuple_length + 1;
    } else {
        return 0;
    }
    if (!freya_value_enum_is_fused(&value)) {
        freya_runtime_pool_slots(value.enum_payload, 1);
    }
    return 1;
}

/* Releases one owned child in a single depth-first pass
   in exactly the frame walk's order - children in
   reverse, storage pooled after its children - without a
   worklist frame per level and without pre-scanning the
   shape, to a bounded recursion depth. Returns 1 when
   the value released in full, 0 when it is untouched and
   must take the frame walk, and 2 when a suffix released
   and the unreleased prefix is named by pending frames,
   outermost first, for the caller to push below any
   frame of its own: the frame walk then continues the
   same depth-first order, pooling each ancestor after
   its prefix, so order, pooling, cycle-root buffering,
   collection, and finalizer extraction match the frame
   walk child for child.
 *
 * A child that finishes inline - a scalar, a string, or
   an array-like object another owner keeps alive, whose
   decrement buffers a possible cycle root and can
   collect - releases at its turn through
   release_leaf_child, and every later sibling is checked
   after it, exactly as the frame walk checks it. A
   structure, tuple, or eligible bare container descends;
   an enumeration descends into its payload, the slotted
   slot read directly so a reference wrapper there stays
   untouched for the frame walk, an inline enumeration
   carrying no slot to pool. Anything else - a SHARED
   container at its last owner, a generator or future at
   its last owner, a dynamic value, a channel - returns 0
   untouched, so its frame-walk points stay exact; inside
   a descending parent it stops the pass and the pending
   frame hands it to the frame walk at its turn. The
   depth bound keeps the pass off the C stack's mercy on
   a hostile or deeply nested value: past it the pending
   frame continues on the worklist, where the next level
   attempts in bulk again. A fused enum payload slot
   pools with its containing allocation, never here,
   exactly as the frame walk pools it; a pending slotted
   enumeration frame carries no remaining child, only the
   slot pooling after its payload prefix. */
static int release_bulk_attempt(FreyaValue value, int depth,
                                ReleaseFrame *pending,
                                size_t *pending_count,
                                size_t *bulk_count) {
    size_t i;
    size_t count;
    size_t bulk = 0;
    const FreyaValue *fields;
    *pending_count = 0;
    *bulk_count = 0;
    if (value.kind != FREYA_TYPE_STRUCT &&
        value.kind != FREYA_TYPE_TUPLE &&
        value.kind != FREYA_TYPE_ENUM &&
        release_leaf_child(value)) {
        return 1;
    }
    if (depth == 0) {
        return 0;
    }
    if (value.kind == FREYA_TYPE_ENUM) {
        FreyaValue payload =
            freya_value_enum_is_inline(&value)
                ? freya_value_enum_payload_borrowed(&value)
                : *value.enum_payload;
        ReleaseFrame child_pending[RELEASE_BULK_DEPTH];
        size_t child_count = 0;
        size_t child_bulk = 0;
        int result = release_bulk_attempt(
            payload, depth - 1, child_pending, &child_count,
            &child_bulk);
        if (result == 0) {
            return 0;
        }
        *bulk_count = child_bulk + 1;
        if (result == 2) {
            size_t at = 0;
            if (!freya_value_enum_is_inline(&value)) {
                pending[at].value = value;
                pending[at].remaining = 0;
                at++;
            }
            for (i = 0; i < child_count; i++) {
                pending[at + i] = child_pending[i];
            }
            *pending_count = at + child_count;
            return 2;
        }
        if (!freya_value_enum_is_inline(&value) &&
            !freya_value_enum_is_fused(&value)) {
            freya_runtime_pool_slots(value.enum_payload, 1);
        }
        return 1;
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        count = value.struct_decl->fields.count;
        fields = value.struct_fields;
    } else if (value.kind == FREYA_TYPE_TUPLE) {
        count = value.tuple_length;
        fields = value.tuple_fields;
    } else if (release_bulk_bare_container(value)) {
        count = value.array->length;
        fields = value.array->items;
        /* The frame walk removes a buffered possible root
           when it begins the container, before its
           children; the attempt descends at the same
           point. */
        freya_gc_on_array_free(value.array);
    } else {
        return 0;
    }
    i = count;
    while (i > 0) {
        FreyaValue child;
        ReleaseFrame child_pending[RELEASE_BULK_DEPTH];
        size_t child_count = 0;
        size_t child_bulk = 0;
        int result;
        i--;
        child = fields[i];
        if (child.kind <= FREYA_TYPE_STRING) {
            /* The scalar and string children between
               container children - map keys above all -
               release here without a call. */
            if (child.kind == FREYA_TYPE_STRING &&
                child.string->refcount <
                    FREYA_REFCOUNT_IMMORTAL &&
                --child.string->refcount == 0) {
                pool_free_string(child.string);
            }
            bulk++;
            continue;
        }
        if (release_bulk_fast(child, &child_bulk)) {
            bulk += child_bulk + 1;
            continue;
        }
        result = release_bulk_attempt(child, depth - 1,
                                      child_pending,
                                      &child_count,
                                      &child_bulk);
        if (result != 0) {
            bulk += child_bulk + 1;
        }
        if (result == 1) {
            continue;
        }
        pending[0].value = value;
        pending[0].remaining = result == 2 ? i : i + 1;
        if (result == 2) {
            size_t j;
            for (j = 0; j < child_count; j++) {
                pending[1 + j] = child_pending[j];
            }
            *pending_count = 1 + child_count;
        } else {
            *pending_count = 1;
        }
        *bulk_count = bulk;
        return 2;
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        release_pool_struct_inline(value);
    } else if (value.kind == FREYA_TYPE_TUPLE) {
        release_pool_tuple_inline(value);
    } else {
        /* The count is the one edge being released, so
           pooling is the whole decrement. */
        freya_runtime_pool_array(value.array);
    }
    *bulk_count = bulk;
    return 1;
}

/* Pushes pending frames from a partial bulk attempt,
   outermost first, so the innermost prefix releases
   first and each ancestor pools after it. */
static void release_push_pending(const ReleaseFrame *pending,
                                 size_t pending_count) {
    size_t i;
    for (i = 0; i < pending_count; i++) {
        release_push_frame(pending[i].value,
                           pending[i].remaining);
    }
}

/* Releases an eligible nested bare container whose items
   are scalars, strings, or leaf shapes, in one reverse
   pass inline in the caller's loop, with no attempt call
   or pending frames: the array of arrays and the map of
   arrays above all. Returns 1 when the container released
   in full and pooled, and 2 when a suffix released and
   remaining names the unreleased prefix for the caller to
   frame below its own frame, exactly where the frame
   walk would continue. The buffered-root removal runs
   before the items, at the frame walk's container-begin
   point. */
static inline int release_bulk_container_pass(
    FreyaValue value, size_t *remaining, size_t *bulk_count) {
    size_t i = value.array->length;
    size_t bulk = 0;
    freya_gc_on_array_free(value.array);
    while (i > 0) {
        FreyaValue child;
        size_t child_bulk = 0;
        i--;
        child = value.array->items[i];
        if (child.kind <= FREYA_TYPE_STRING) {
            if (child.kind == FREYA_TYPE_STRING &&
                child.string->refcount <
                    FREYA_REFCOUNT_IMMORTAL &&
                --child.string->refcount == 0) {
                pool_free_string(child.string);
            }
            bulk++;
            continue;
        }
        if (release_bulk_fast(child, &child_bulk)) {
            bulk += child_bulk + 1;
            continue;
        }
        *remaining = i + 1;
        *bulk_count = bulk;
        return 2;
    }
    freya_runtime_pool_array(value.array);
    *bulk_count = bulk;
    return 1;
}

/* Test/diagnostic counter, never shown in program output:
   container items and fields the bulk walk below released
   inline instead of through a worklist frame, on this
   thread. It lets a regression bound the bulk teardown of a shape
   without measuring time, as the collection probe counter
   bounds probing. */
static FREYA_TLS size_t bulk_release_items;

size_t freya_runtime_bulk_release_items(void) {
    return bulk_release_items;
}

/* Tears down a bare array, map, or set in one reverse
   pass, releasing every item inline through the bulk
   attempt - an entries snapshot, a string-to-structure
   map, an array of enumerations over structures, an
   array of bare arrays - with no worklist frame per
   item, in exactly the frame walk's order: items in
   reverse, fields, payloads, and nested items in
   reverse, storage pooled after its children, the array
   pooled last. A slab tuple drops the slab count as its
   turn comes and the last sibling pools the slab, as the
   frame walk pooled it; a slab a popped tuple still
   names stays alive by the same arithmetic. An item the
   attempt leaves untouched, or releases only in suffix,
   hands the unreleased prefix to the frame walk below
   this container's frame, which checks each remaining
   child at its release time exactly as before, so a
   mixed container bulks its suffix. */
/* Drops a deferred slab tuple count, pooling the slab
   when the last sibling it names is gone. The bulk walk
   defers the count over a run of slab tuples - an entries
   snapshot above all - and flushes it before the next
   item that is not one of them, so the slab pools at the
   same point the frame walk's last sibling pooled it. */
static inline void release_flush_slab(
    const FreyaValue **slab_base, size_t *slab_tuples) {
    TupleSlab *slab;
    if (*slab_tuples == 0) {
        return;
    }
    slab = (TupleSlab *)*slab_base;
    slab->refcount -= *slab_tuples;
    if (slab->refcount == 0) {
        freya_runtime_pool_slots(slab, slab->slots);
    }
    *slab_base = NULL;
    *slab_tuples = 0;
}

static int release_bulk_array(FreyaValue value) {
    size_t i;
    size_t bulk_items = 0;
    if (value.kind != FREYA_TYPE_ARRAY &&
        value.kind != FREYA_TYPE_MAP &&
        value.kind != FREYA_TYPE_SET) {
        return 0;
    }
    i = value.array->length;
    if (i > 0 &&
        value.array->items[i - 1].kind == FREYA_TYPE_TUPLE &&
        value.array->items[i - 1].value_aux != 0) {
        /* A slab-tuple suffix - an entries snapshot above
           all - releases in its own loop, deferring the
           slab count over the run and flushing it before
           the first item that is not one of them, so the
           slab pools at the same point the frame walk's
           last sibling pooled it. Keeping the slab state
           out of the general loop below keeps that loop's
           register pressure where it was. */
        const FreyaValue *slab_base = NULL;
        size_t slab_tuples = 0;
        while (i > 0) {
            FreyaValue item = value.array->items[i - 1];
            const FreyaValue *base;
            size_t j;
            int leaf_fields = 1;
            if (item.kind != FREYA_TYPE_TUPLE ||
                item.value_aux == 0) {
                break;
            }
            for (j = 0; j < item.tuple_length; j++) {
                if (!release_bulk_leaf(item.tuple_fields[j])) {
                    leaf_fields = 0;
                    break;
                }
            }
            if (!leaf_fields) {
                break;
            }
            base = item.tuple_fields - item.value_aux;
            if (slab_base != NULL && slab_base != base) {
                release_flush_slab(&slab_base, &slab_tuples);
            }
            j = item.tuple_length;
            while (j > 0) {
                j--;
                release_bulk_leaf_value(item.tuple_fields[j]);
            }
            slab_base = base;
            slab_tuples++;
            bulk_items++;
            i--;
        }
        release_flush_slab(&slab_base, &slab_tuples);
    }
    while (i > 0) {
        FreyaValue item;
        i--;
        item = value.array->items[i];
        if (item.kind <= FREYA_TYPE_STRING) {
            /* The scalar and string items between container
               items - map keys above all - release here
               without a call. */
            if (item.kind == FREYA_TYPE_STRING &&
                item.string->refcount <
                    FREYA_REFCOUNT_IMMORTAL &&
                --item.string->refcount == 0) {
                pool_free_string(item.string);
            }
            bulk_items++;
            continue;
        }
        {
            ReleaseFrame pending[RELEASE_BULK_DEPTH];
            size_t pending_count = 0;
            size_t item_bulk = 0;
            int result;
            FreyaValue container = freya_value_void();
            int enum_slot = 0;
            if (release_bulk_bare_container(item)) {
                container = item;
            } else if (item.kind == FREYA_TYPE_ENUM) {
                FreyaValue payload =
                    freya_value_enum_is_inline(&item)
                        ? freya_value_enum_payload_borrowed(
                              &item)
                        : *item.enum_payload;
                if (release_bulk_bare_container(payload)) {
                    container = payload;
                    enum_slot =
                        !freya_value_enum_is_inline(&item);
                }
            }
            if (container.kind != FREYA_TYPE_VOID) {
                size_t remaining = 0;
                result = release_bulk_container_pass(
                    container, &remaining, &item_bulk);
                bulk_items += item_bulk + 1 +
                              (item.kind == FREYA_TYPE_ENUM
                                   ? 1
                                   : 0);
                if (result == 1) {
                    if (enum_slot &&
                        !freya_value_enum_is_fused(&item)) {
                        freya_runtime_pool_slots(
                            item.enum_payload, 1);
                    }
                    continue;
                }
                bulk_release_items += bulk_items;
                release_push_frame(value, i);
                if (enum_slot) {
                    release_push_frame(item, 0);
                }
                release_push_frame(container, remaining);
                return 1;
            }
            if (release_bulk_fast(item, &item_bulk)) {
                bulk_items += item_bulk + 1;
                continue;
            }
            result = release_bulk_attempt(
                item, RELEASE_BULK_DEPTH, pending,
                &pending_count, &item_bulk);
            bulk_items += item_bulk;
            if (result == 1) {
                bulk_items++;
                continue;
            }
            bulk_release_items += bulk_items;
            if (result == 2) {
                /* The item suffix released inline; this
                   container frame goes below the item
                   prefix frames, so the prefix releases
                   before the items before it and this
                   container pools last. */
                bulk_release_items++;
                release_push_frame(value, i);
                release_push_pending(pending, pending_count);
            } else {
                release_push_frame(value, i + 1);
            }
            return 1;
        }
    }
    bulk_release_items += bulk_items;
    freya_runtime_pool_array(value.array);
    return 1;
}

/* Begins tearing down a container whose storage this release
   owns outright: an array-like object whose count already
   reached zero, or struct, tuple, or slotted-enum storage.
   A suspended generator or future with deferred cleanups is
   extracted to the finalizer queue instead and its children
   are not released here; the queue owns them. */
static void release_begin_container(FreyaValue value) {
    if (freya_value_is_array_like(value.kind)) {
        freya_gc_on_array_free(value.array);
        if (freya_gc_extract_generator_drop(value.array,
                                            value.kind)) {
            return;
        }
        if (release_bulk_array(value)) {
            return;
        }
        release_push_frame(value, value.array->length);
        return;
    }
    if (value.kind == FREYA_TYPE_STRUCT ||
        value.kind == FREYA_TYPE_TUPLE ||
        (value.kind == FREYA_TYPE_ENUM &&
         !freya_value_enum_is_inline(&value))) {
        ReleaseFrame pending[RELEASE_BULK_DEPTH];
        size_t pending_count = 0;
        size_t bulk_count = 0;
        int result = release_bulk_attempt(
            value, RELEASE_BULK_DEPTH, pending,
            &pending_count, &bulk_count);
        bulk_release_items += bulk_count;
        if (result == 2) {
            release_push_pending(pending, pending_count);
        } else if (result == 0) {
            /* A slotted enumeration over a payload the
               attempt leaves untouched: the frame walk
               releases the payload and pools the slot. */
            release_push_frame(value, 1);
        }
    }
}

/* Releases one owned child reference with the full inline
   semantics: scalars own nothing, a string or array-like
   child decrements and only begins teardown at zero, and a
   child still referenced elsewhere is buffered as a possible
   cycle root at the same point the recursive walk buffered
   it. An inline enum payload is a single word, so releasing
   it is releasing that word's reference and cannot nest. */
static void release_child(FreyaValue value) {
    if (value.kind < FREYA_TYPE_STRING) {
        return;
    }
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount < FREYA_REFCOUNT_IMMORTAL &&
            --value.string->refcount == 0) {
            pool_free_string(value.string);
        }
        return;
    }
    if (freya_value_is_array_like(value.kind)) {
        if (value.array->refcount >= FREYA_REFCOUNT_IMMORTAL) {
            return;
        }
        if (--value.array->refcount != 0) {
            freya_gc_on_array_decrement(value.array);
            return;
        }
        release_begin_container(value);
        return;
    }
    if (value.kind == FREYA_TYPE_ENUM &&
        freya_value_enum_is_inline(&value)) {
        release_child(freya_value_enum_payload_borrowed(&value));
        return;
    }
    release_begin_container(value);
}

/* The child at index of a frame's container. The frame's
   remaining count is decremented before the call, so index
   walks the children in reverse construction order. */
static FreyaValue release_frame_child(const ReleaseFrame *frame,
                                      size_t index) {
    FreyaValue value = frame->value;
    if (freya_value_is_array_like(value.kind)) {
        return value.array->items[index];
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        return value.struct_fields[index];
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        return value.tuple_fields[index];
    }
    return *value.enum_payload; /* slotted enum: the one child */
}

/* Pools a frame's storage after its last child released:
   the array pool hook (channel and join-handle disposal)
   runs here, after the children and with the items still
   readable, and a fused enum payload slot pools with its
   containing allocation, never separately. */
static void release_pool_frame(FreyaValue value) {
    if (freya_value_is_array_like(value.kind)) {
        freya_runtime_pool_array(value.array);
        return;
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        freya_runtime_pool_struct_storage(value);
        return;
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        freya_runtime_pool_tuple_storage(value);
        return;
    }
    if (!freya_value_enum_is_fused(&value)) {
        freya_runtime_pool_slots(value.enum_payload, 1);
    }
}

/* The string/array refcount was already decremented to zero by
   the inline freya_value_release; struct/tuple/enum storage is
   released here in full. */
void freya_value_release_slow(FreyaValue value) {
    size_t base = release_stack_count;
    if (value.kind == FREYA_TYPE_STRING) {
        pool_free_string(value.string);
        return;
    }
    if (value.kind == FREYA_TYPE_ENUM &&
        freya_value_enum_is_inline(&value)) {
        /* Release the inline payload; there is no slot
           to pool. */
        release_child(freya_value_enum_payload_borrowed(&value));
    } else {
        release_begin_container(value);
    }
    while (release_stack_count > base) {
        ReleaseFrame *frame =
            &release_stack[release_stack_count - 1];
        if (frame->remaining > 0) {
            FreyaValue child;
            frame->remaining--;
            child = release_frame_child(frame, frame->remaining);
            /* The child copy is taken before releasing it:
               the release may grow the worklist, run a
               collection, or pool other storage, and none
               of that may move the child being released.
               The frame itself is re-fetched by index on
               the next iteration. */
            release_child(child);
        } else {
            FreyaValue done = frame->value;
            release_stack_count--;
            release_pool_frame(done);
        }
    }
}
