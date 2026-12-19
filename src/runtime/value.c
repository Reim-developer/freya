#include "freya/value.h"
#include "freya/ast.h"

#include "freya/gc.h"

#include <stdlib.h>
#include <string.h>

/* A void value is all zero bytes: kind FREYA_TYPE_VOID is 0 and
   every payload field is zero, so memset initializes void slots. */
_Static_assert(FREYA_TYPE_VOID == 0, "void kind must be zero");

static size_t live_objects;
static size_t total_allocations;

static void *runtime_xmalloc(size_t size) {
    void *ptr = malloc(size == 0 ? 1 : size);
    if (ptr == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
    }
    live_objects++;
    total_allocations++;
    return ptr;
}

static void *runtime_xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        fputs("freya: out of memory\n", stderr);
        exit(2);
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
            fputs("freya: out of memory\n", stderr);
            exit(2);
        }
        capacity *= 2;
    }
    return capacity;
}

static void runtime_free(void *ptr) {
    live_objects--;
    free(ptr);
}

void freya_runtime_free_object(void *ptr) {
    runtime_free(ptr);
}

size_t freya_runtime_live_objects(void) {
    return live_objects;
}

size_t freya_runtime_total_allocations(void) {
    return total_allocations;
}

FreyaValue freya_value_string(const char *data, size_t length) {
    FreyaValue value = freya_value_void();
    FreyaString *string =
        (FreyaString *)runtime_xmalloc(sizeof *string + length + 1);
    string->refcount = 1;
    string->length = length;
    string->capacity = length;
    memcpy(string->data, data, length);
    string->data[length] = '\0';
    value.kind = FREYA_TYPE_STRING;
    value.string = string;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_string_concat(const FreyaValue *left,
                                     const FreyaValue *right) {
    FreyaValue value = freya_value_void();
    size_t length = left->string->length + right->string->length;
    FreyaString *string =
        (FreyaString *)runtime_xmalloc(sizeof *string + length + 1);
    string->refcount = 1;
    string->length = length;
    string->capacity = length;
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
    array = (FreyaArray *)runtime_xmalloc(
        sizeof *array + capacity * sizeof(FreyaValue));
    array->refcount = 1;
    array->length = length;
    array->capacity = capacity;
    array->gc_trial = 0;
    array->gc_color = FREYA_GC_BLACK;
    array->gc_buffered = 0;
    memset(array->items, 0, capacity * sizeof *array->items);
    value.kind = FREYA_TYPE_ARRAY;
    value.array = array;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_array(size_t length) {
    return freya_value_array_with_capacity(length, length);
}

void freya_value_array_reserve(FreyaValue *value, size_t min_capacity) {
    FreyaArray *array = value->array;
    size_t capacity;
    FreyaArray *grown;
    if (array->capacity >= min_capacity) {
        return;
    }
    capacity = grown_capacity(array->capacity, min_capacity);
    grown = (FreyaArray *)runtime_xrealloc(
        array, sizeof *grown + capacity * sizeof(FreyaValue));
    /* Slots past the old capacity start void; slots between
       length and the old capacity already are. */
    memset(grown->items + grown->capacity, 0,
           (capacity - grown->capacity) * sizeof *grown->items);
    freya_gc_on_array_move(array, grown);
    grown->capacity = capacity;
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
        left.string = (FreyaString *)runtime_xrealloc(
            left.string, sizeof *left.string + capacity + 1);
        left.string->capacity = capacity;
    }
    /* memmove keeps this correct even if right's bytes ever
       overlap left's buffer. */
    memmove(left.string->data + left.string->length, right.string->data,
            right.string->length);
    left.string->length = needed;
    left.string->data[needed] = '\0';
    freya_value_release(right);
    return left;
}

FreyaValue freya_value_struct(const FreyaStructDecl *decl) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_STRUCT;
    value.struct_decl = decl;
    value.struct_fields = (FreyaValue *)runtime_xmalloc(
        decl->fields.count * sizeof(FreyaValue));
    memset(value.struct_fields, 0,
           decl->fields.count * sizeof *value.struct_fields);
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_tuple(size_t length) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_TUPLE;
    value.tuple_length = length;
    value.tuple_fields = (FreyaValue *)runtime_xmalloc(
        (length == 0 ? 1 : length) * sizeof(FreyaValue));
    memset(value.tuple_fields, 0,
           length * sizeof *value.tuple_fields);
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_enum(const FreyaEnumDecl *decl, size_t variant,
                            FreyaValue payload) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_ENUM;
    value.enum_decl = decl;
    value.enum_variant = variant;
    value.enum_payload =
        (FreyaValue *)runtime_xmalloc(sizeof *value.enum_payload);
    *value.enum_payload = payload;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_heap(FreyaTypeKind kind, size_t length) {
    FreyaValue value = freya_value_array(length);
    value.kind = kind;
    return value;
}

FreyaValue freya_value_retain_slow(FreyaValue value) {
    if (value.kind == FREYA_TYPE_STRING) {
        value.string->refcount++;
        return value;
    }
    if (value.kind == FREYA_TYPE_ARRAY ||
        value.kind == FREYA_TYPE_FUNCTION ||
        value.kind == FREYA_TYPE_ITERATOR ||
        value.kind == FREYA_TYPE_CELL ||
        value.kind == FREYA_TYPE_MAP ||
        value.kind == FREYA_TYPE_SET ||
        value.kind == FREYA_TYPE_DYN) {
        value.array->refcount++;
        return value;
    }
    if (value.kind == FREYA_TYPE_ENUM) {
        return freya_value_enum(value.enum_decl, value.enum_variant,
                                freya_value_retain(*value.enum_payload));
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        FreyaValue copy = freya_value_tuple(value.tuple_length);
        size_t i;
        for (i = 0; i < value.tuple_length; i++) {
            copy.tuple_fields[i] =
                freya_value_retain(value.tuple_fields[i]);
        }
        return copy;
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        FreyaValue copy = freya_value_struct(value.struct_decl);
        size_t i;
        for (i = 0; i < value.struct_decl->fields.count; i++) {
            copy.struct_fields[i] =
                freya_value_retain(value.struct_fields[i]);
        }
        return copy;
    }
    return value;
}

/* The string/array refcount was already decremented to zero by
   the inline freya_value_release; struct/tuple/enum storage is
   released here in full. */
void freya_value_release_slow(FreyaValue value) {
    size_t i;
    if (value.kind == FREYA_TYPE_STRING) {
        runtime_free(value.string);
        return;
    }
    if (value.kind == FREYA_TYPE_ARRAY ||
        value.kind == FREYA_TYPE_FUNCTION ||
        value.kind == FREYA_TYPE_ITERATOR ||
        value.kind == FREYA_TYPE_CELL ||
        value.kind == FREYA_TYPE_MAP ||
        value.kind == FREYA_TYPE_SET ||
        value.kind == FREYA_TYPE_DYN) {
        freya_gc_on_array_free(value.array);
        for (i = 0; i < value.array->length; i++) {
            freya_value_release(value.array->items[i]);
        }
        runtime_free(value.array);
        return;
    }
    if (value.kind == FREYA_TYPE_STRUCT) {
        for (i = 0; i < value.struct_decl->fields.count; i++) {
            freya_value_release(value.struct_fields[i]);
        }
        runtime_free(value.struct_fields);
        return;
    }
    if (value.kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < value.tuple_length; i++) {
            freya_value_release(value.tuple_fields[i]);
        }
        runtime_free(value.tuple_fields);
        return;
    }
    if (value.kind == FREYA_TYPE_ENUM) {
        freya_value_release(*value.enum_payload);
        runtime_free(value.enum_payload);
        return;
    }
}
