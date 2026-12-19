#include "runtime/value.h"

#include "runtime/gc.h"

#include <stdlib.h>
#include <string.h>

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

FreyaValue freya_value_void(void) {
    FreyaValue value;
    memset(&value, 0, sizeof value);
    value.kind = FREYA_TYPE_VOID;
    return value;
}

FreyaValue freya_value_int(int64_t number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_INT;
    value.int_value = number;
    return value;
}

FreyaValue freya_value_float(double number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_FLOAT;
    value.float_value = number;
    return value;
}

FreyaValue freya_value_bool(int boolean) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_BOOL;
    value.bool_value = boolean;
    return value;
}

FreyaValue freya_value_sized_int(FreyaTypeKind kind, int64_t number) {
    FreyaValue value = freya_value_void();
    value.kind = kind;
    value.int_value = number;
    return value;
}

FreyaValue freya_value_u64(uint64_t number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_U64;
    value.uint_value = number;
    return value;
}

FreyaValue freya_value_char(uint32_t codepoint) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_CHAR;
    value.int_value = (int64_t)codepoint;
    return value;
}

FreyaValue freya_value_f32(float number) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_F32;
    value.float_value = (double)number;
    return value;
}

FreyaValue freya_value_string(const char *data, size_t length) {
    FreyaValue value = freya_value_void();
    FreyaString *string =
        (FreyaString *)runtime_xmalloc(sizeof *string + length + 1);
    string->refcount = 1;
    string->length = length;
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
    memcpy(string->data, left->string->data, left->string->length);
    memcpy(string->data + left->string->length, right->string->data,
           right->string->length);
    string->data[length] = '\0';
    value.kind = FREYA_TYPE_STRING;
    value.string = string;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_array(size_t length) {
    FreyaValue value = freya_value_void();
    FreyaArray *array = (FreyaArray *)runtime_xmalloc(
        sizeof *array + length * sizeof(FreyaValue));
    size_t i;
    array->refcount = 1;
    array->length = length;
    array->gc_trial = 0;
    array->gc_color = FREYA_GC_BLACK;
    array->gc_buffered = 0;
    for (i = 0; i < length; i++) {
        array->items[i] = freya_value_void();
    }
    value.kind = FREYA_TYPE_ARRAY;
    value.array = array;
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_struct(const FreyaStructDecl *decl) {
    FreyaValue value = freya_value_void();
    size_t i;
    value.kind = FREYA_TYPE_STRUCT;
    value.struct_decl = decl;
    value.struct_fields = (FreyaValue *)runtime_xmalloc(
        decl->fields.count * sizeof(FreyaValue));
    for (i = 0; i < decl->fields.count; i++) {
        value.struct_fields[i] = freya_value_void();
    }
    freya_gc_on_allocation();
    return value;
}

FreyaValue freya_value_tuple(size_t length) {
    FreyaValue value = freya_value_void();
    size_t i;
    value.kind = FREYA_TYPE_TUPLE;
    value.tuple_length = length;
    value.tuple_fields = (FreyaValue *)runtime_xmalloc(
        (length == 0 ? 1 : length) * sizeof(FreyaValue));
    for (i = 0; i < length; i++) {
        value.tuple_fields[i] = freya_value_void();
    }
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

FreyaValue freya_value_range(int64_t start, int64_t end, int inclusive) {
    FreyaValue value = freya_value_void();
    value.kind = FREYA_TYPE_RANGE;
    value.range_start = start;
    value.range_end = end;
    value.range_inclusive = inclusive;
    return value;
}

FreyaValue freya_value_heap(FreyaTypeKind kind, size_t length) {
    FreyaValue value = freya_value_array(length);
    value.kind = kind;
    return value;
}

FreyaValue freya_value_retain(FreyaValue value) {
    if (value.kind == FREYA_TYPE_STRING) {
        value.string->refcount++;
        return value;
    }
    if (value.kind == FREYA_TYPE_ARRAY ||
        value.kind == FREYA_TYPE_FUNCTION ||
        value.kind == FREYA_TYPE_ITERATOR ||
        value.kind == FREYA_TYPE_CELL ||
        value.kind == FREYA_TYPE_MAP ||
        value.kind == FREYA_TYPE_SET) {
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

void freya_value_release(FreyaValue value) {
    size_t i;
    if (value.kind == FREYA_TYPE_STRING) {
        if (--value.string->refcount == 0) {
            runtime_free(value.string);
        }
        return;
    }
    if (value.kind == FREYA_TYPE_ARRAY ||
        value.kind == FREYA_TYPE_FUNCTION ||
        value.kind == FREYA_TYPE_ITERATOR ||
        value.kind == FREYA_TYPE_CELL ||
        value.kind == FREYA_TYPE_MAP ||
        value.kind == FREYA_TYPE_SET) {
        if (--value.array->refcount == 0) {
            freya_gc_on_array_free(value.array);
            for (i = 0; i < value.array->length; i++) {
                freya_value_release(value.array->items[i]);
            }
            runtime_free(value.array);
        } else {
            freya_gc_on_array_decrement(value.array);
        }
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
