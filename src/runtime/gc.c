#include "freya/gc.h"
#include "freya/ast.h"

#include <stdlib.h>

#include "core/alloc.h"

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
   trial deletion decrements once per internal edge. */
typedef void (*EdgeVisit)(FreyaArray *child, void *context);

static void visit_value_edges(const FreyaValue *value, EdgeVisit visit,
                              void *context) {
    size_t i;
    if (freya_value_is_array_like(value->kind)) {
        visit(value->array, context);
        return;
    }
    if (value->kind == FREYA_TYPE_STRUCT) {
        for (i = 0; i < value->struct_decl->fields.count; i++) {
            visit_value_edges(&value->struct_fields[i], visit, context);
        }
    }
    if (value->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < value->tuple_length; i++) {
            visit_value_edges(&value->tuple_fields[i], visit, context);
        }
    }
    if (value->kind == FREYA_TYPE_ENUM) {
        visit_value_edges(value->enum_payload, visit, context);
    }
}

/* The element loop inlines the common cases: kinds up to STRING
   (void, the numerics, char, bool, and string itself) hold no
   array edge, so a map of strings to ints or a JSON array of
   numbers walks with one comparison per element instead of a
   recursive call per element. Only array-like elements and the
   struct/tuple/enum containers that can hide an array reach the
   callback path. */
_Static_assert(FREYA_TYPE_VOID < FREYA_TYPE_STRING &&
                   FREYA_TYPE_BOOL < FREYA_TYPE_STRING &&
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
   after releasing its fields. */
static void collect_value_contents(FreyaValue value) {
    size_t i;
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
    if (value.kind == FREYA_TYPE_STRUCT) {
        for (i = 0; i < value.struct_decl->fields.count; i++) {
            collect_value_contents(value.struct_fields[i]);
        }
        cycle_objects_collected++;
        freya_runtime_pool_slots(value.struct_fields,
                                     value.struct_decl->fields.count);
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < value.tuple_length; i++) {
            collect_value_contents(value.tuple_fields[i]);
        }
        cycle_objects_collected++;
        freya_runtime_pool_slots(value.tuple_fields,
                                     value.tuple_length);
    }
    if (value.kind == FREYA_TYPE_ENUM) {
        collect_value_contents(*value.enum_payload);
        cycle_objects_collected++;
        freya_runtime_pool_slots(value.enum_payload, 1);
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
    free(roots);
    free(snapshot_roots);
    free(gray_stack.items);
    free(work_stack.items);
    roots = NULL;
    snapshot_roots = NULL;
    gray_stack.items = NULL;
    work_stack.items = NULL;
    gray_stack.count = 0;
    gray_stack.capacity = 0;
    work_stack.count = 0;
    work_stack.capacity = 0;
    roots_count = 0;
    roots_capacity = 0;
    snapshot_capacity = 0;
}
