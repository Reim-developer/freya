#include "freya/gc.h"
#include "freya/ast.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "runtime/gc_internal.h"

#define FREYA_GC_DEFAULT_ROOT_THRESHOLD 256
#define FREYA_GC_ALLOCATION_INTERVAL 4096

/* Per-thread collector state, matching the per-thread heap in
   value.c: collection never scans another thread's objects. */
#if defined(_MSC_VER)
#define FREYA_TLS __declspec(thread)
#else
#define FREYA_TLS __thread
#endif
static FREYA_TLS FreyaArray **roots;
static FREYA_TLS size_t roots_count;
static FREYA_TLS size_t roots_capacity;
static FREYA_TLS size_t root_threshold = FREYA_GC_DEFAULT_ROOT_THRESHOLD;
static FREYA_TLS size_t allocations_since_collection;
static FREYA_TLS size_t collections;
static FREYA_TLS size_t cycle_objects_collected;
static FREYA_TLS int collecting;

/* Growable worklist of array objects; explicit stacks keep long
   cycle chains off the C call stack. */
typedef struct ArrayStack {
    FreyaArray **items;
    size_t count;
    size_t capacity;
} ArrayStack;

/* Collector worklists, reused across collections: a collection
   used to allocate and free three growable buffers every time,
   which churned malloc on exactly the programs that collect
   most. Reuse is safe because collecting excludes reentry, and
   each collection empties the stacks before returning. The
   snapshot buffer swaps with the roots buffer, so roots buffered
   by releases during a collection land in the other buffer and
   never overwrite the snapshot being walked. */
static FREYA_TLS ArrayStack gray_stack;
static FREYA_TLS ArrayStack work_stack;
static FREYA_TLS FreyaArray **snapshot_roots;
static FREYA_TLS size_t snapshot_capacity;

static inline void stack_push(ArrayStack *stack, FreyaArray *array) {
    if (stack->count == stack->capacity) {
        stack->capacity = stack->capacity == 0 ? 64 : stack->capacity * 2;
        stack->items = (FreyaArray **)freya_xrealloc(
            stack->items, stack->capacity * sizeof *stack->items);
    }
    stack->items[stack->count++] = array;
}

/* Calls visit(child) once per edge from value to an array, descending
   through struct fields. Duplicate edges are reported per occurrence:
   trial deletion decrements once per internal edge.

   The descent is iterative on an explicit frame stack, not
   recursive: a value nested 200,000 containers deep inside a
   cycle (a tuple chain stored in a white array, say) used to
   overflow the C stack during marking, before collection
   even reached the contents walk. Frames walk children in
   forward order and expand a container before its next
   sibling, so edges are reported in exactly the recursive
   walk's depth-first pre-order and gray order, trial counts,
   and finalizer candidate order are unchanged. The stack is
   thread-local scratch retained across collections, like
   the gray and work stacks; a nested walk (none of the edge
   callbacks re-enter today) would work above a base offset
   and pop only its own frames. Growing it fails only
   through freya_xrealloc, the fatal E1008 out-of-memory
   exit, and it is not charged to the embedding memory cap,
   so a collection in progress is never interrupted by a
   cap breach. */
typedef void (*EdgeVisit)(FreyaArray *child, void *context);
typedef struct EdgeFrame {
    const FreyaValue *items;
    size_t count;
    size_t next;
} EdgeFrame;
static FREYA_TLS EdgeFrame *edge_stack;
static FREYA_TLS size_t edge_stack_count;
static FREYA_TLS size_t edge_stack_capacity;

static void edge_push_frame(const FreyaValue *items, size_t count) {
    if (edge_stack_count == edge_stack_capacity) {
        size_t capacity =
            edge_stack_capacity == 0 ? 64 : edge_stack_capacity * 2;
        if (capacity < edge_stack_capacity ||
            capacity > SIZE_MAX / sizeof *edge_stack) {
            freya_oom();
        }
        edge_stack_capacity = capacity;
        edge_stack = (EdgeFrame *)freya_xrealloc(
            edge_stack, capacity * sizeof *edge_stack);
    }
    edge_stack[edge_stack_count].items = items;
    edge_stack[edge_stack_count].count = count;
    edge_stack[edge_stack_count].next = 0;
    edge_stack_count++;
}

static void visit_value_edges(const FreyaValue *value, EdgeVisit visit,
                              void *context) {
    size_t base;
    if (freya_value_is_array_like(value->kind)) {
        visit(value->array, context);
        return;
    }
    if (value->kind != FREYA_TYPE_STRUCT &&
        value->kind != FREYA_TYPE_TUPLE &&
        value->kind != FREYA_TYPE_ENUM) {
        return; /* scalars and strings hold no array edge */
    }
    if (value->kind == FREYA_TYPE_ENUM &&
        freya_value_enum_is_inline(value)) {
        /* The slot word holds the payload itself: an
           array-like payload is an edge from the enum,
           and a scalar or string payload holds none. */
        FreyaValue payload =
            freya_value_enum_payload_borrowed(value);
        if (freya_value_is_array_like(payload.kind)) {
            visit(payload.array, context);
        }
        return;
    }
    base = edge_stack_count;
    edge_push_frame(value, 1);
    while (edge_stack_count > base) {
        EdgeFrame *frame = &edge_stack[edge_stack_count - 1];
        const FreyaValue *child;
        if (frame->next >= frame->count) {
            edge_stack_count--;
            continue;
        }
        child = &frame->items[frame->next++];
        if (freya_value_is_array_like(child->kind)) {
            visit(child->array, context);
        } else if (child->kind == FREYA_TYPE_STRUCT) {
            edge_push_frame(child->struct_fields,
                            child->struct_decl->fields.count);
        } else if (child->kind == FREYA_TYPE_TUPLE) {
            edge_push_frame(child->tuple_fields,
                            child->tuple_length);
        } else if (child->kind == FREYA_TYPE_ENUM) {
            if (freya_value_enum_is_inline(child)) {
                FreyaValue payload =
                    freya_value_enum_payload_borrowed(child);
                if (freya_value_is_array_like(payload.kind)) {
                    visit(payload.array, context);
                }
            } else {
                edge_push_frame(child->enum_payload, 1);
            }
        }
        /* Scalars and strings hold no array edge. The frame
           pointer is re-fetched by index each iteration:
           pushing a child frame may move the stack. */
    }
}

/* The element loop inlines the common cases: kinds up to STRING
   (void, the numerics, character, boolean, and string itself) hold no
   array edge, so a map of strings to ints or a JSON array of
   numbers walks with one comparison per element instead of a
   recursive call per element. Only array-like elements and the
   struct/tuple/enum containers that can hide an array reach the
   callback path. */
_Static_assert(FREYA_TYPE_VOID < FREYA_TYPE_STRING &&
                   FREYA_TYPE_BOOLEAN < FREYA_TYPE_STRING &&
                   FREYA_TYPE_STRING < FREYA_TYPE_ARRAY,
               "scalar kinds must sort below STRING");
static void visit_array_edges(FreyaArray *array, EdgeVisit visit,
                              void *context) {
    size_t i;
    for (i = 0; i < array->length; i++) {
        const FreyaValue *item = &array->items[i];
        if (item->kind <= FREYA_TYPE_STRING) {
            continue;
        }
        if (freya_value_is_array_like(item->kind)) {
            visit(item->array, context);
        } else if (item->kind == FREYA_TYPE_STRUCT ||
                   item->kind == FREYA_TYPE_TUPLE ||
                   item->kind == FREYA_TYPE_ENUM) {
            visit_value_edges(item, visit, context);
        }
    }
}


/* Generator-drop finalizer queue. Deterministic release and
   cycle collection only enqueue here; the VM drains the queue
   at safe points, because cleanup is Freya code and neither
   the value layer nor the collector has a VM to run it on.
   The queue owns the generator state, suspended stack, and
   deferred records, so cleanup can resurrect the iterator
   (it then pulls as done) or any value reachable from the
   stack and cleanups. */
static FREYA_TLS FreyaGeneratorFinalizer *finalizers;
FREYA_TLS size_t freya_gc_finalizer_pending;

size_t *freya_gc_finalizer_pending_count(void) {
    return &freya_gc_finalizer_pending;
}

size_t *freya_gc_roots_count(void) {
    return &roots_count;
}

size_t *freya_gc_root_threshold(void) {
    return &root_threshold;
}
static FREYA_TLS size_t finalizer_capacity;
static FREYA_TLS uint64_t finalizer_sequence;

static int generator_finalizer_candidate(FreyaArray *array) {
    FreyaValue stack;
    FreyaValue defers;
    if (array->length != FREYA_GEN_SLOTS ||
        array->items[FREYA_GEN_SLOT_KIND].kind != FREYA_TYPE_INTEGER ||
        array->items[FREYA_GEN_SLOT_KIND].integer_value !=
            FREYA_GENERATOR_ITERATOR_KIND ||
        array->items[FREYA_GEN_SLOT_STATE].kind != FREYA_TYPE_INTEGER ||
        array->items[FREYA_GEN_SLOT_STATE].integer_value != 0 ||
        array->items[FREYA_GEN_SLOT_TAG].kind != FREYA_TYPE_INTEGER ||
        array->items[FREYA_GEN_SLOT_TAG].integer_value !=
            FREYA_GENERATOR_STATE_TAG ||
        array->items[FREYA_GEN_SLOT_PROGRAM].kind != FREYA_TYPE_INTEGER ||
        array->items[FREYA_GEN_SLOT_PROGRAM].integer_value == 0) {
        return 0;
    }
    stack = array->items[FREYA_GEN_SLOT_STACK];
    defers = array->items[FREYA_GEN_SLOT_DEFERS];
    return stack.kind == FREYA_TYPE_ARRAY &&
           defers.kind == FREYA_TYPE_ARRAY &&
           defers.array->length > 0 &&
           defers.array->length % 2 == 0;
}

static int future_finalizer_candidate(FreyaArray *array) {
    FreyaValue stack;
    FreyaValue defers;
    int64_t state;
    if (array->length != FREYA_FUT_SLOTS ||
        array->items[FREYA_FUT_SLOT_STATE].kind != FREYA_TYPE_INTEGER ||
        array->items[FREYA_FUT_SLOT_PRIMITIVE].kind !=
            FREYA_TYPE_INTEGER ||
        array->items[FREYA_FUT_SLOT_PRIMITIVE].integer_value != 0 ||
        array->items[FREYA_FUT_SLOT_FUNCTION].kind !=
            FREYA_TYPE_INTEGER ||
        array->items[FREYA_FUT_SLOT_FUNCTION].integer_value < 0 ||
        array->items[FREYA_FUT_SLOT_TAG].kind != FREYA_TYPE_INTEGER ||
        array->items[FREYA_FUT_SLOT_TAG].integer_value !=
            FREYA_FUTURE_STATE_TAG ||
        array->items[FREYA_FUT_SLOT_PROGRAM].kind !=
            FREYA_TYPE_INTEGER ||
        array->items[FREYA_FUT_SLOT_PROGRAM].integer_value == 0) {
        return 0;
    }
    state = array->items[FREYA_FUT_SLOT_STATE].integer_value;
    if (state != 0 && state != 2) {
        return 0; /* pending or waiting only */
    }
    stack = array->items[FREYA_FUT_SLOT_STACK];
    defers = array->items[FREYA_FUT_SLOT_DEFERS];
    return stack.kind == FREYA_TYPE_ARRAY &&
           defers.kind == FREYA_TYPE_ARRAY &&
           defers.array->length > 0 &&
           defers.array->length % 2 == 0;
}

static int frame_finalizer_candidate(FreyaArray *array) {
    return generator_finalizer_candidate(array) ||
           future_finalizer_candidate(array);
}

static FreyaGeneratorFinalizer enqueue_generator_finalizer(
    FreyaArray *array, int retain, FreyaTypeKind kind) {
    FreyaGeneratorFinalizer record;
    int is_future = future_finalizer_candidate(array);
    record.state = freya_value_void();
    record.state.kind = kind;
    record.state.array = array;
    record.waiting = freya_value_void();
    if (is_future) {
        record.stack = array->items[FREYA_FUT_SLOT_STACK];
        record.stack_count =
            (size_t)array->items[FREYA_FUT_SLOT_STACK_COUNT]
                .integer_value;
        record.waiting = array->items[FREYA_FUT_SLOT_WAITING_ON];
        record.defers = array->items[FREYA_FUT_SLOT_DEFERS];
        record.program = (const void *)(uintptr_t)
            array->items[FREYA_FUT_SLOT_PROGRAM].integer_value;
    } else {
        record.stack = array->items[FREYA_GEN_SLOT_STACK];
        record.stack_count =
            (size_t)array->items[FREYA_GEN_SLOT_STACK_COUNT]
                .integer_value;
        record.defers = array->items[FREYA_GEN_SLOT_DEFERS];
        record.program = (const void *)(uintptr_t)
            array->items[FREYA_GEN_SLOT_PROGRAM].integer_value;
    }
    if (retain) {
        /* Cycle extraction: the queue takes a new reference to
           the state, whose cycle edges still point at it, but
           stack, waiting, and defers ownership transfers out
           of the state slots voided below. Retaining them as
           well would leave a phantom reference after the queue
           releases its record, rooting the suspended stack
           forever. */
        array->refcount++;
    } else {
        /* The deterministic drop already decremented the count
           to zero; the queue takes that reference back. */
        array->refcount = 1;
    }
    if (is_future) {
        array->items[FREYA_FUT_SLOT_STACK] = freya_value_void();
        array->items[FREYA_FUT_SLOT_STACK_COUNT] =
            freya_value_integer(0);
        array->items[FREYA_FUT_SLOT_STATE] = freya_value_integer(5);
        array->items[FREYA_FUT_SLOT_WAITING_ON] =
            freya_value_void();
        array->items[FREYA_FUT_SLOT_DEFERS] = freya_value_void();
    } else {
        array->items[FREYA_GEN_SLOT_STACK] = freya_value_void();
        array->items[FREYA_GEN_SLOT_STACK_COUNT] =
            freya_value_integer(0);
        array->items[FREYA_GEN_SLOT_STATE] = freya_value_integer(2);
        array->items[FREYA_GEN_SLOT_DEFERS] = freya_value_void();
    }
    array->gc_color = FREYA_GC_BLACK;
    array->gc_buffered = 0;
    if (freya_gc_finalizer_pending == finalizer_capacity) {
        finalizer_capacity =
            finalizer_capacity == 0 ? 8 : finalizer_capacity * 2;
        finalizers = (FreyaGeneratorFinalizer *)freya_xrealloc(
            finalizers,
            finalizer_capacity * sizeof *finalizers);
    }
    record.sequence = ++finalizer_sequence;
    finalizers[freya_gc_finalizer_pending++] = record;
    return record;
}

int freya_gc_extract_generator_drop(FreyaArray *array,
                                    FreyaTypeKind kind) {
    if (!frame_finalizer_candidate(array)) {
        return 0;
    }
    enqueue_generator_finalizer(array, 0, kind);
    return 1;
}

uint64_t freya_gc_finalizer_sequence(void) {
    return finalizer_sequence;
}

int freya_gc_take_generator_finalizer_after(
    const void *program, uint64_t after_sequence,
    FreyaGeneratorFinalizer *out) {
    size_t i;
    for (i = 0; i < freya_gc_finalizer_pending; i++) {
        if ((program == NULL || finalizers[i].program == program) &&
            finalizers[i].sequence > after_sequence) {
            *out = finalizers[i];
            memmove(finalizers + i, finalizers + i + 1,
                    (freya_gc_finalizer_pending - i - 1) * sizeof *finalizers);
            freya_gc_finalizer_pending--;
            return 1;
        }
    }
    return 0;
}

int freya_gc_take_generator_finalizer(
    const void *program, FreyaGeneratorFinalizer *out) {
    return freya_gc_take_generator_finalizer_after(program, 0,
                                                   out);
}

int freya_gc_has_generator_finalizer(const void *program) {
    size_t i;
    for (i = 0; i < freya_gc_finalizer_pending; i++) {
        if (finalizers[i].program == program) {
            return 1;
        }
    }
    return 0;
}

void freya_gc_discard_generator_finalizers(const void *program) {
    FreyaGeneratorFinalizer record;
    while (freya_gc_take_generator_finalizer(program, &record)) {
        freya_value_release(record.stack);
        freya_value_release(record.waiting);
        freya_value_release(record.defers);
        freya_value_release(record.state);
    }
}

/* Pointer set for finalizer reachability walks. Collection
   excludes reentry, and these walks run only inside it. */
typedef struct PointerSet {
    FreyaArray **slots;
    size_t count;
    size_t capacity;
} PointerSet;

static int pointer_set_insert(PointerSet *set, FreyaArray *array) {
    size_t mask;
    size_t at;
    if ((set->count + 1) * 2 >= set->capacity) {
        size_t capacity = set->capacity == 0 ? 64 : set->capacity * 2;
        FreyaArray **slots = (FreyaArray **)freya_xrealloc(
            NULL, capacity * sizeof *slots);
        size_t i;
        memset(slots, 0, capacity * sizeof *slots);
        for (i = 0; i < set->capacity; i++) {
            FreyaArray *old = set->slots[i];
            size_t slot;
            if (old == NULL) continue;
            slot = ((uintptr_t)old >> 4) & (capacity - 1);
            while (slots[slot] != NULL) {
                slot = (slot + 1) & (capacity - 1);
            }
            slots[slot] = old;
        }
        free(set->slots);
        set->slots = slots;
        set->capacity = capacity;
    }
    mask = set->capacity - 1;
    at = ((uintptr_t)array >> 4) & mask;
    while (set->slots[at] != NULL) {
        if (set->slots[at] == array) {
            return 0;
        }
        at = (at + 1) & mask;
    }
    set->slots[at] = array;
    set->count++;
    return 1;
}

typedef struct FinalizerWalk {
    PointerSet visited;
    ArrayStack work;
    EdgeVisit visit;
    void *context;
} FinalizerWalk;

static void finalizer_walk_edge(FreyaArray *child, void *context) {
    FinalizerWalk *walk = (FinalizerWalk *)context;
    if (pointer_set_insert(&walk->visited, child)) {
        walk->visit(child, walk->context);
        stack_push(&walk->work, child);
    }
}

/* Walks every array reachable from a finalizer's suspended
   stack and deferred records, each exactly once. */
static void walk_finalizer_reachable(FreyaValue stack,
                                     FreyaValue waiting,
                                     FreyaValue defers,
                                     EdgeVisit visit,
                                     void *context) {
    FinalizerWalk walk;
    memset(&walk, 0, sizeof walk);
    walk.visit = visit;
    walk.context = context;
    visit_value_edges(&stack, finalizer_walk_edge, &walk);
    visit_value_edges(&waiting, finalizer_walk_edge, &walk);
    visit_value_edges(&defers, finalizer_walk_edge, &walk);
    while (walk.work.count > 0) {
        FreyaArray *node = walk.work.items[--walk.work.count];
        visit_array_edges(node, finalizer_walk_edge, &walk);
    }
    free(walk.visited.slots);
    free(walk.work.items);
}

typedef struct NestedMark {
    FreyaArray **candidates;
    size_t candidate_count;
    size_t current;
    uint8_t *nested;
} NestedMark;

static void mark_nested_candidate(FreyaArray *child, void *context) {
    NestedMark *mark = (NestedMark *)context;
    size_t i;
    for (i = 0; i < mark->candidate_count; i++) {
        if (i != mark->current && mark->candidates[i] == child) {
            mark->nested[i] = 1;
        }
    }
}

static void blacken_white(FreyaArray *child, void *context) {
    (void)context;
    if (child->gc_color == FREYA_GC_WHITE) {
        child->gc_color = FREYA_GC_BLACK;
    }
}

/* Extracts suspended generators with deferred cleanups from
   the white (garbage) set before contents release. A generator
   reachable from another candidate's stack or cleanups is not
   extracted separately: the outer finalizer releases it in
   reverse local-declaration order, which enqueues it then. The whole
   subgraph reachable from an extracted finalizer is blackened
   so collection neither pools it nor releases its contents
   before cleanup runs; after the finalizer, the queue releases
   its references and the next collection reclaims whatever
   cleanup did not resurrect. */
static void extract_cycle_finalizers(ArrayStack *gray) {
    FreyaArray **candidates;
    uint8_t *nested;
    size_t candidate_count = 0;
    size_t i;
    candidates = (FreyaArray **)freya_xrealloc(
        NULL, (gray->count == 0 ? 1 : gray->count) *
                  sizeof *candidates);
    for (i = 0; i < gray->count; i++) {
        FreyaArray *node = gray->items[i];
        if (node->gc_color == FREYA_GC_WHITE &&
            frame_finalizer_candidate(node)) {
            candidates[candidate_count++] = node;
        }
    }
    if (candidate_count == 0) {
        free(candidates);
        return;
    }
    nested = (uint8_t *)freya_xrealloc(NULL, candidate_count);
    memset(nested, 0, candidate_count);
    for (i = 0; i < candidate_count; i++) {
        NestedMark mark;
        mark.candidates = candidates;
        mark.candidate_count = candidate_count;
        mark.current = i;
        mark.nested = nested;
        if (future_finalizer_candidate(candidates[i])) {
            walk_finalizer_reachable(
                candidates[i]->items[FREYA_FUT_SLOT_STACK],
                candidates[i]->items[FREYA_FUT_SLOT_WAITING_ON],
                candidates[i]->items[FREYA_FUT_SLOT_DEFERS],
                mark_nested_candidate, &mark);
        } else {
            walk_finalizer_reachable(
                candidates[i]->items[FREYA_GEN_SLOT_STACK],
                freya_value_void(),
                candidates[i]->items[FREYA_GEN_SLOT_DEFERS],
                mark_nested_candidate, &mark);
        }
    }
    for (i = 0; i < candidate_count; i++) {
        FreyaGeneratorFinalizer record;
        if (nested[i]) {
            continue;
        }
        record = enqueue_generator_finalizer(
            candidates[i], 1,
            future_finalizer_candidate(candidates[i])
                ? FREYA_TYPE_FUTURE
                : FREYA_TYPE_ITERATOR);
        walk_finalizer_reachable(record.stack, record.waiting,
                                 record.defers, blacken_white,
                                 NULL);
    }
    free(nested);
    free(candidates);
}

/* Mark-gray phase. */
typedef struct MarkContext {
    ArrayStack *gray;
    ArrayStack *work;
} MarkContext;

static void mark_edge(FreyaArray *child, void *context) {
    MarkContext *mark = (MarkContext *)context;
    if (child->gc_color != FREYA_GC_GRAY) {
        child->gc_color = FREYA_GC_GRAY;
        child->gc_trial = child->refcount;
        stack_push(mark->gray, child);
        stack_push(mark->work, child);
    }
    child->gc_trial--;
}

static void mark_gray(FreyaArray *root, MarkContext *mark) {
    if (root->gc_color == FREYA_GC_GRAY) {
        return;
    }
    root->gc_color = FREYA_GC_GRAY;
    root->gc_trial = root->refcount;
    stack_push(mark->gray, root);
    stack_push(mark->work, root);
    while (mark->work->count > 0) {
        FreyaArray *node = mark->work->items[--mark->work->count];
        visit_array_edges(node, mark_edge, mark);
    }
}

/* Liveness propagation from externally referenced gray objects. */
static void live_edge(FreyaArray *child, void *context) {
    ArrayStack *work = (ArrayStack *)context;
    if (child->gc_color == FREYA_GC_GRAY) {
        child->gc_color = FREYA_GC_BLACK;
        stack_push(work, child);
    }
}

/* Releases the contents of a white (garbage) array element: strings
   and black arrays lose the reference the garbage held, white arrays
   are freed by the collector itself, struct field storage is freed
   after releasing its fields.

   The contents walk is iterative on an explicit frame stack,
   for the same reason as visit_value_edges above: garbage
   nested 200,000 containers deep segfaulted the recursive
   walk. Children are processed in forward order and storage
   is pooled only after every child, with the collected-object
   count incremented at the same point, so the observable
   order is the recursive walk's exactly. Releasing a
   non-white child can re-enter the release worklist in
   value.c but never this walk: collecting excludes a nested
   collection, so no second contents walk starts while one
   is running; the base offset keeps that true by
   construction if a future callback ever re-enters. The
   stack is uncharged thread-local scratch like the other
   collector stacks, and growing it fails only through
   freya_xrealloc, the fatal E1008 out-of-memory exit. */
typedef struct CollectFrame {
    FreyaValue value;
    size_t next;
} CollectFrame;
static FREYA_TLS CollectFrame *collect_stack;
static FREYA_TLS size_t collect_stack_count;
static FREYA_TLS size_t collect_stack_capacity;

static void collect_push_frame(FreyaValue value) {
    if (collect_stack_count == collect_stack_capacity) {
        size_t capacity = collect_stack_capacity == 0
                              ? 64
                              : collect_stack_capacity * 2;
        if (capacity < collect_stack_capacity ||
            capacity > SIZE_MAX / sizeof *collect_stack) {
            freya_oom();
        }
        collect_stack_capacity = capacity;
        collect_stack = (CollectFrame *)freya_xrealloc(
            collect_stack, capacity * sizeof *collect_stack);
    }
    collect_stack[collect_stack_count].value = value;
    collect_stack[collect_stack_count].next = 0;
    collect_stack_count++;
}

/* Processes one garbage element: leaf contents release
   immediately, a struct, tuple, or slotted enum pushes a
   frame so its children process before its storage pools. */
static void collect_begin(FreyaValue value) {
    if (value.kind < FREYA_TYPE_STRING) {
        return; /* void and scalars own nothing */
    }
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount == 1) {
            cycle_objects_collected++;
        }
        freya_value_release(value);
        return;
    }
    if (freya_value_is_array_like(value.kind)) {
        if (value.array->gc_color != FREYA_GC_WHITE) {
            freya_value_release(value);
        }
        return;
    }
    if (value.kind == FREYA_TYPE_ENUM &&
        freya_value_enum_is_inline(&value)) {
        /* Release the inline payload contents; there is
           no slot to pool, even when the enum sits
           inside a collected cycle. The payload is a
           single word, so this cannot nest. */
        collect_begin(freya_value_enum_payload_borrowed(&value));
        return;
    }
    if (value.kind == FREYA_TYPE_STRUCT ||
        value.kind == FREYA_TYPE_TUPLE ||
        value.kind == FREYA_TYPE_ENUM) {
        collect_push_frame(value);
    }
}

static size_t collect_frame_children(FreyaValue value) {
    if (value.kind == FREYA_TYPE_STRUCT) {
        return value.struct_decl->fields.count;
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        return value.tuple_length;
    }
    return 1; /* slotted enum: the payload */
}

static FreyaValue collect_frame_child(FreyaValue value,
                                      size_t index) {
    if (value.kind == FREYA_TYPE_STRUCT) {
        return value.struct_fields[index];
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        return value.tuple_fields[index];
    }
    return *value.enum_payload;
}

/* Pools a frame's storage after its last child processed,
   counting the collected object exactly where the recursive
   walk counted it. A fused enum payload slot pools with its
   containing allocation - the structure field array or
   the payload slab - never separately, and is not
   counted separately either. */
static void collect_pool_frame(FreyaValue value) {
    if (value.kind == FREYA_TYPE_STRUCT) {
        /* A slab structure counts once, when the last
           sibling pools the slab: the slab is one heap
           object, however many structures named it. */
        if (freya_runtime_pool_struct_storage(value)) {
            cycle_objects_collected++;
        }
        return;
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        /* A slab tuple counts once, when the last sibling
           pools the slab: the slab is one heap object,
           however many tuples named it. */
        if (freya_runtime_pool_tuple_storage(value)) {
            cycle_objects_collected++;
        }
        return;
    }
    if (!freya_value_enum_is_fused(&value)) {
        cycle_objects_collected++;
        freya_runtime_pool_slots(value.enum_payload, 1);
    }
}

static void collect_value_contents(FreyaValue value) {
    size_t base = collect_stack_count;
    collect_begin(value);
    while (collect_stack_count > base) {
        CollectFrame *frame =
            &collect_stack[collect_stack_count - 1];
        if (frame->next < collect_frame_children(frame->value)) {
            FreyaValue child = collect_frame_child(
                frame->value, frame->next);
            frame->next++;
            /* The child copy is taken before processing it:
               processing may grow the stack, release other
               storage, or enqueue a finalizer, and none of
               that may move the child. The frame is
               re-fetched by index on the next iteration. */
            collect_begin(child);
        } else {
            FreyaValue done = frame->value;
            collect_stack_count--;
            collect_pool_frame(done);
        }
    }
}

void freya_gc_collect(void) {
    FreyaArray **snapshot;
    size_t snapshot_count;
    size_t snapshot_cap;
    size_t i;
    ArrayStack *gray = &gray_stack;
    ArrayStack *work = &work_stack;
    MarkContext mark;
    if (collecting || roots_count == 0) {
        return;
    }
    collecting = 1;
    collections++;
    allocations_since_collection = 0;
    /* Swap the roots buffer with the snapshot buffer: releases
       during this collection buffer new roots into the old
       snapshot storage, clear of the snapshot being walked. */
    snapshot = roots;
    snapshot_count = roots_count;
    snapshot_cap = roots_capacity;
    roots = snapshot_roots;
    roots_count = 0;
    roots_capacity = snapshot_capacity;
    snapshot_roots = snapshot;
    snapshot_capacity = snapshot_cap;
    gray->count = 0;
    work->count = 0;
    for (i = 0; i < snapshot_count; i++) {
        snapshot[i]->gc_buffered = 0;
    }
    mark.gray = gray;
    mark.work = work;
    for (i = 0; i < snapshot_count; i++) {
        if (snapshot[i]->gc_color == FREYA_GC_PURPLE) {
            mark_gray(snapshot[i], &mark);
        }
    }
    /* Gray objects with trial count above zero are referenced from
       outside the trial subgraph; they and their gray descendants
       are live. The rest are garbage. */
    for (i = 0; i < gray->count; i++) {
        if (gray->items[i]->gc_color == FREYA_GC_GRAY &&
            gray->items[i]->gc_trial > 0) {
            gray->items[i]->gc_color = FREYA_GC_BLACK;
            stack_push(work, gray->items[i]);
        }
    }
    while (work->count > 0) {
        FreyaArray *node = work->items[--work->count];
        visit_array_edges(node, live_edge, work);
    }
    for (i = 0; i < gray->count; i++) {
        if (gray->items[i]->gc_color == FREYA_GC_GRAY) {
            gray->items[i]->gc_color = FREYA_GC_WHITE;
        }
    }
    extract_cycle_finalizers(gray);
    /* Two phases: release every white array's contents while all
       white arrays are still allocated (contents processing reads
       the color of array children), then free the arrays. */
    for (i = 0; i < gray->count; i++) {
        FreyaArray *node = gray->items[i];
        size_t j;
        if (node->gc_color != FREYA_GC_WHITE) {
            continue;
        }
        for (j = 0; j < node->length; j++) {
            collect_value_contents(node->items[j]);
        }
    }
    for (i = 0; i < gray->count; i++) {
        FreyaArray *node = gray->items[i];
        if (node->gc_color != FREYA_GC_WHITE) {
            continue;
        }
        node->gc_color = FREYA_GC_BLACK;
        cycle_objects_collected++;
        freya_runtime_pool_array(node);
    }
    gray->count = 0;
    work->count = 0;
    collecting = 0;
}

void freya_gc_on_array_decrement(FreyaArray *array) {
    if (array->gc_color != FREYA_GC_PURPLE) {
        array->gc_color = FREYA_GC_PURPLE;
    }
    if (!array->gc_buffered) {
        if (roots_count == roots_capacity) {
            roots_capacity = roots_capacity == 0 ? 64 : roots_capacity * 2;
            roots = (FreyaArray **)freya_xrealloc(roots,
                                               roots_capacity * sizeof *roots);
        }
        roots[roots_count++] = array;
        array->gc_buffered = 1;
    }
    if (!collecting && root_threshold > 0 && roots_count >= root_threshold) {
        freya_gc_collect();
    }
}

void freya_gc_on_array_free(FreyaArray *array) {
    size_t i;
    if (!array->gc_buffered) {
        return;
    }
    for (i = 0; i < roots_count; i++) {
        if (roots[i] == array) {
            roots[i] = roots[--roots_count];
            break;
        }
    }
    array->gc_buffered = 0;
}

void freya_gc_on_array_move(uintptr_t from_address, FreyaArray *to) {
    size_t i;
    /* The old storage may already be freed by the realloc; the
       buffered flag was copied into the grown object. */
    if (!to->gc_buffered || from_address == (uintptr_t)to) {
        return;
    }
    for (i = 0; i < roots_count; i++) {
        if ((uintptr_t)roots[i] == from_address) {
            roots[i] = to;
            break;
        }
    }
}

void freya_gc_on_allocation(void) {
    size_t interval;
    allocations_since_collection++;
    if (collecting || root_threshold == 0 || roots_count == 0 ||
        allocations_since_collection < FREYA_GC_ALLOCATION_INTERVAL) {
        return;
    }
    /* The allocation interval scales with the live heap: a
       collection walks the subgraph reachable from the possible
       roots, which for a large live collection (a 100k-entry map
       whose array is decremented by every method call) costs
       O(live). A fixed 4096-allocation interval made that
       quadratic; half the live count keeps collection amortized
       O(1) per allocation while bounding unreachable cycles to
       a fraction of the live heap. */
    interval = freya_runtime_live_objects() / 2;
    if (interval < FREYA_GC_ALLOCATION_INTERVAL) {
        interval = FREYA_GC_ALLOCATION_INTERVAL;
    }
    if (allocations_since_collection >= interval) {
        freya_gc_collect();
    }
}

size_t freya_gc_collections(void) {
    return collections;
}

size_t freya_gc_cycle_objects_collected(void) {
    return cycle_objects_collected;
}

size_t freya_gc_set_root_threshold(size_t threshold) {
    size_t previous = root_threshold;
    root_threshold = threshold;
    return previous;
}

void freya_gc_thread_cleanup(void) {
    freya_gc_collect();
    freya_gc_discard_generator_finalizers(NULL);
    free(finalizers);
    finalizers = NULL;
    freya_gc_finalizer_pending = 0;
    finalizer_capacity = 0;
    free(roots);
    free(snapshot_roots);
    free(gray_stack.items);
    free(work_stack.items);
    free(edge_stack);
    free(collect_stack);
    roots = NULL;
    snapshot_roots = NULL;
    gray_stack.items = NULL;
    work_stack.items = NULL;
    gray_stack.count = 0;
    gray_stack.capacity = 0;
    work_stack.count = 0;
    work_stack.capacity = 0;
    edge_stack = NULL;
    edge_stack_count = 0;
    edge_stack_capacity = 0;
    collect_stack = NULL;
    collect_stack_count = 0;
    collect_stack_capacity = 0;
    roots_count = 0;
    roots_capacity = 0;
    snapshot_capacity = 0;
}
