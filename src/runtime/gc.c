#include "freya/gc.h"
#include "freya/ast.h"

#include <stdlib.h>

#define FREYA_GC_DEFAULT_ROOT_THRESHOLD 256
#define FREYA_GC_ALLOCATION_INTERVAL 4096

static FreyaArray **roots;
static size_t roots_count;
static size_t roots_capacity;
static size_t root_threshold = FREYA_GC_DEFAULT_ROOT_THRESHOLD;
static size_t allocations_since_collection;
static size_t collections;
static size_t cycle_objects_collected;
static int collecting;

static void *gc_xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    return grown;
}

/* Growable worklist of array objects; explicit stacks keep long
   cycle chains off the C call stack. */
typedef struct ArrayStack {
    FreyaArray **items;
    size_t count;
    size_t capacity;
} ArrayStack;

static void stack_push(ArrayStack *stack, FreyaArray *array) {
    if (stack->count == stack->capacity) {
        stack->capacity = stack->capacity == 0 ? 64 : stack->capacity * 2;
        stack->items = (FreyaArray **)gc_xrealloc(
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
    if (value->kind == FREYA_TYPE_ARRAY ||
        value->kind == FREYA_TYPE_FUNCTION ||
        value->kind == FREYA_TYPE_ITERATOR ||
        value->kind == FREYA_TYPE_CELL ||
        value->kind == FREYA_TYPE_MAP ||
        value->kind == FREYA_TYPE_SET ||
        value->kind == FREYA_TYPE_DYN) {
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

static void visit_array_edges(FreyaArray *array, EdgeVisit visit,
                              void *context) {
    size_t i;
    for (i = 0; i < array->length; i++) {
        visit_value_edges(&array->items[i], visit, context);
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
    if (value.kind == FREYA_TYPE_STRING) {
        if (value.string->refcount == 1) {
            cycle_objects_collected++;
        }
        freya_value_release(value);
        return;
    }
    if (value.kind == FREYA_TYPE_ARRAY ||
        value.kind == FREYA_TYPE_FUNCTION ||
        value.kind == FREYA_TYPE_ITERATOR ||
        value.kind == FREYA_TYPE_CELL ||
        value.kind == FREYA_TYPE_MAP ||
        value.kind == FREYA_TYPE_SET ||
        value.kind == FREYA_TYPE_DYN) {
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
        freya_runtime_free_object(value.struct_fields);
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < value.tuple_length; i++) {
            collect_value_contents(value.tuple_fields[i]);
        }
        cycle_objects_collected++;
        freya_runtime_free_object(value.tuple_fields);
    }
    if (value.kind == FREYA_TYPE_ENUM) {
        collect_value_contents(*value.enum_payload);
        cycle_objects_collected++;
        freya_runtime_free_object(value.enum_payload);
    }
}

void freya_gc_collect(void) {
    FreyaArray **snapshot;
    size_t snapshot_count;
    size_t i;
    ArrayStack gray = {NULL, 0, 0};
    ArrayStack work = {NULL, 0, 0};
    MarkContext mark;
    if (collecting || roots_count == 0) {
        return;
    }
    collecting = 1;
    collections++;
    allocations_since_collection = 0;
    snapshot = roots;
    snapshot_count = roots_count;
    roots = NULL;
    roots_count = 0;
    roots_capacity = 0;
    for (i = 0; i < snapshot_count; i++) {
        snapshot[i]->gc_buffered = 0;
    }
    mark.gray = &gray;
    mark.work = &work;
    for (i = 0; i < snapshot_count; i++) {
        if (snapshot[i]->gc_color == FREYA_GC_PURPLE) {
            mark_gray(snapshot[i], &mark);
        }
    }
    /* Gray objects with trial count above zero are referenced from
       outside the trial subgraph; they and their gray descendants
       are live. The rest are garbage. */
    for (i = 0; i < gray.count; i++) {
        if (gray.items[i]->gc_color == FREYA_GC_GRAY &&
            gray.items[i]->gc_trial > 0) {
            gray.items[i]->gc_color = FREYA_GC_BLACK;
            stack_push(&work, gray.items[i]);
        }
    }
    while (work.count > 0) {
        FreyaArray *node = work.items[--work.count];
        visit_array_edges(node, live_edge, &work);
    }
    for (i = 0; i < gray.count; i++) {
        if (gray.items[i]->gc_color == FREYA_GC_GRAY) {
            gray.items[i]->gc_color = FREYA_GC_WHITE;
        }
    }
    /* Two phases: release every white array's contents while all
       white arrays are still allocated (contents processing reads
       the color of array children), then free the arrays. */
    for (i = 0; i < gray.count; i++) {
        FreyaArray *node = gray.items[i];
        size_t j;
        if (node->gc_color != FREYA_GC_WHITE) {
            continue;
        }
        for (j = 0; j < node->length; j++) {
            collect_value_contents(node->items[j]);
        }
    }
    for (i = 0; i < gray.count; i++) {
        FreyaArray *node = gray.items[i];
        if (node->gc_color != FREYA_GC_WHITE) {
            continue;
        }
        node->gc_color = FREYA_GC_BLACK;
        cycle_objects_collected++;
        freya_runtime_free_object(node);
    }
    free(gray.items);
    free(work.items);
    free(snapshot);
    collecting = 0;
}

void freya_gc_on_array_decrement(FreyaArray *array) {
    if (array->gc_color != FREYA_GC_PURPLE) {
        array->gc_color = FREYA_GC_PURPLE;
    }
    if (!array->gc_buffered) {
        if (roots_count == roots_capacity) {
            roots_capacity = roots_capacity == 0 ? 64 : roots_capacity * 2;
            roots = (FreyaArray **)gc_xrealloc(roots,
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

void freya_gc_on_array_move(FreyaArray *from, FreyaArray *to) {
    size_t i;
    /* from may already be freed by the realloc; the flag was
       copied into the grown object. */
    if (!to->gc_buffered || from == to) {
        return;
    }
    for (i = 0; i < roots_count; i++) {
        if (roots[i] == from) {
            roots[i] = to;
            break;
        }
    }
}

void freya_gc_on_allocation(void) {
    size_t interval;
    allocations_since_collection++;
    if (collecting || root_threshold == 0 || roots_count == 0) {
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
