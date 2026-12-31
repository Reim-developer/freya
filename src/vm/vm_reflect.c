#include "vm/internal.h"

#include "core/utf8.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Controlled reflection over the compile-time registry snapshot
   (FreyaCompiledProgram.reflect_types) and the declared types of
   the program. Reflection never exposes arbitrary memory: type
   lookup is by registry name, field reads deny private class
   fields, serialization excludes them, and every failure is an
   Maybe/Result value or a JsonValue::Null, never a crash.
   Ordering is registry declaration order everywhere. */

enum {
    JSON_NULL = 0,
    JSON_BOOLEAN = 1,
    JSON_NUMBER = 2,
    JSON_STRING = 3,
    JSON_ARRAY = 4,
    JSON_OBJECT = 5
};

#define REFLECT_MAX_DEPTH 128

static const FreyaIrEnumDecl *json_decl(FreyaVm *vm) {
    size_t i;
    for (i = 0; i < vm->program->enum_count; i++) {
        if (strcmp(vm->program->enums[i]->name, "JsonValue") == 0) {
            return vm->program->enums[i];
        }
    }
    return NULL;
}

static FreyaValue json_value(FreyaVm *vm, size_t variant,
                             FreyaValue payload) {
    return freya_value_enum(json_decl(vm), variant, payload);
}

static FreyaValue json_null(FreyaVm *vm) {
    return json_value(vm, JSON_NULL, freya_value_void());
}

static FreyaValue json_string(const char *text) {
    return freya_value_string(text, strlen(text));
}

static FreyaValue json_string_value(FreyaVm *vm, const char *text) {
    return json_value(vm, JSON_STRING, json_string(text));
}

static FreyaValue json_boolean_value(FreyaVm *vm, int flag) {
    return json_value(vm, JSON_BOOLEAN, freya_value_boolean(flag));
}

static void json_object_put(FreyaVm *vm, FreyaValue *map,
                            const char *key, FreyaValue value) {
    (void)vm;
    freya_vm_map_insert_owned(map, json_string(key), value);
}

static FreyaValue result_json(FreyaVm *vm, size_t enum_index, int ok,
                              FreyaValue payload) {
    return freya_value_enum(vm->program->enums[enum_index], ok ? 0 : 1,
                            payload);
}

static FreyaValue result_error(FreyaVm *vm, size_t enum_index,
                               const char *message) {
    return result_json(vm, enum_index, 0, json_string(message));
}

static FreyaValue result_errorf(FreyaVm *vm, size_t enum_index,
                                const char *format, const char *a,
                                const char *b) {
    char buffer[512];
    snprintf(buffer, sizeof buffer, format, a, b);
    return result_error(vm, enum_index, buffer);
}

/* Exact registry name, or a unique unqualified suffix (the part
   after the last module dot, before any instantiation arguments).
   Ambiguous or unknown names yield NULL. */
static const FreyaReflectType *reflect_lookup(FreyaVm *vm,
                                              const char *name,
                                              size_t length) {
    const FreyaReflectType *found = NULL;
    size_t i;
    for (i = 0; i < vm->program->reflect_type_count; i++) {
        const FreyaReflectType *type = &vm->program->reflect_types[i];
        if (strlen(type->name) == length &&
            strncmp(type->name, name, length) == 0) {
            return type;
        }
    }
    for (i = 0; i < vm->program->reflect_type_count; i++) {
        const FreyaReflectType *type = &vm->program->reflect_types[i];
        const char *base = strrchr(type->name, '.');
        const char *angle;
        size_t base_length;
        base = base == NULL ? type->name : base + 1;
        angle = strstr(base, " OF ");
        base_length = angle == NULL ? strlen(base)
                                    : (size_t)(angle - base);
        if (base_length == length &&
            strncmp(base, name, length) == 0) {
            if (found != NULL && found != type) {
                return NULL;
            }
            found = type;
        }
    }
    return found;
}

static FreyaValue string_array_json(FreyaVm *vm, const char **items,
                                    size_t count) {
    FreyaValue array = freya_value_array(count);
    size_t i;
    for (i = 0; i < count; i++) {
        array.array->items[i] = json_string_value(vm, items[i]);
    }
    return json_value(vm, JSON_ARRAY, array);
}

static FreyaValue annotations_json(
    FreyaVm *vm, const FreyaReflectAnnotation *annotations,
    size_t count) {
    FreyaValue array = freya_value_array(count);
    size_t i;
    for (i = 0; i < count; i++) {
        FreyaValue entry = freya_vm_map_new();
        FreyaValue arguments = freya_vm_map_new();
        size_t a;
        json_object_put(vm, &entry, "name",
                        json_string_value(vm, annotations[i].name));
        for (a = 0; a < annotations[i].arg_count; a++) {
            const FreyaReflectAnnotationArg *arg =
                &annotations[i].args[a];
            FreyaValue value;
            switch ((FreyaAnnotationConstKind)arg->kind) {
            case FREYA_ANNOTATION_CONST_STRING:
            case FREYA_ANNOTATION_CONST_NAME:
                value = json_string_value(
                    vm, arg->text == NULL ? "" : arg->text);
                break;
            case FREYA_ANNOTATION_CONST_INTEGER:
                value = json_value(
                    vm, JSON_NUMBER,
                    freya_value_float((double)arg->integer_value));
                break;
            case FREYA_ANNOTATION_CONST_FLOAT:
                value = json_value(vm, JSON_NUMBER,
                                   freya_value_float(
                                       arg->float_value));
                break;
            case FREYA_ANNOTATION_CONST_BOOLEAN:
                value = json_boolean_value(vm, arg->boolean_value);
                break;
            default:
                value = json_null(vm);
                break;
            }
            json_object_put(vm, &arguments, arg->name, value);
        }
        json_object_put(vm, &entry, "arguments",
                        json_value(vm, JSON_OBJECT, arguments));
        array.array->items[i] = json_value(vm, JSON_OBJECT, entry);
    }
    return json_value(vm, JSON_ARRAY, array);
}

static FreyaValue type_info_json(FreyaVm *vm,
                                 const FreyaReflectType *type) {
    FreyaValue map = freya_vm_map_new();
    FreyaValue fields = freya_value_array(type->field_count);
    FreyaValue methods = freya_value_array(type->method_count);
    FreyaValue variants = freya_value_array(type->variant_count);
    size_t i;
    json_object_put(vm, &map, "name", json_string_value(vm, type->name));
    json_object_put(vm, &map, "kind", json_string_value(vm, type->kind));
    json_object_put(vm, &map, "is_public",
                    json_boolean_value(vm, type->is_pub));
    json_object_put(vm, &map, "type_params",
                    string_array_json(vm, type->type_params,
                                      type->type_param_count));
    for (i = 0; i < type->field_count; i++) {
        FreyaValue field = freya_vm_map_new();
        json_object_put(vm, &field, "name",
                        json_string_value(vm, type->fields[i].name));
        json_object_put(vm, &field, "type_name",
                        json_string_value(vm,
                                          type->fields[i].type_name));
        json_object_put(vm, &field, "is_public",
                        json_boolean_value(vm, type->fields[i].is_pub));
        json_object_put(
            vm, &field, "is_reference",
            json_boolean_value(vm, type->fields[i].is_reference));
        json_object_put(
            vm, &field, "is_mutable",
            json_boolean_value(vm, type->fields[i].is_mutable));
        json_object_put(
            vm, &field, "annotations",
            annotations_json(vm, type->fields[i].annotations,
                             type->fields[i].annotation_count));
        fields.array->items[i] = json_value(vm, JSON_OBJECT, field);
    }
    json_object_put(vm, &map, "fields",
                    json_value(vm, JSON_ARRAY, fields));
    for (i = 0; i < type->method_count; i++) {
        const FreyaReflectMethod *method = &type->methods[i];
        FreyaValue entry = freya_vm_map_new();
        json_object_put(vm, &entry, "name",
                        json_string_value(vm, method->name));
        json_object_put(vm, &entry, "signature",
                        json_string_value(vm, method->signature));
        json_object_put(vm, &entry, "declaring_trait",
                        method->declaring_trait == NULL
                            ? json_null(vm)
                            : json_string_value(
                                  vm, method->declaring_trait));
        json_object_put(vm, &entry, "param_type_names",
                        string_array_json(vm, method->param_type_names,
                                          method->param_count));
        json_object_put(vm, &entry, "return_type_name",
                        json_string_value(vm,
                                          method->return_type_name));
        json_object_put(vm, &entry, "is_public",
                        json_boolean_value(vm, method->is_pub));
        json_object_put(vm, &entry, "is_static",
                        json_boolean_value(vm, method->is_static));
        json_object_put(vm, &entry, "is_property",
                        json_boolean_value(vm, method->is_property));
        json_object_put(vm, &entry, "is_property_setter",
                        json_boolean_value(vm, method->is_property_setter));
        json_object_put(vm, &entry, "is_constructor",
                        json_boolean_value(vm, method->is_constructor));
        json_object_put(vm, &entry, "mutable_self",
                        json_boolean_value(vm, method->mutable_self));
        json_object_put(vm, &entry, "reference_self",
                        json_boolean_value(vm,
                                           method->reference_self));
        json_object_put(
            vm, &entry, "return_is_reference",
            json_boolean_value(vm, method->return_is_reference));
        json_object_put(vm, &entry, "has_default",
                        json_boolean_value(vm, method->has_default));
        json_object_put(
            vm, &entry, "annotations",
            annotations_json(vm, method->annotations,
                             method->annotation_count));
        methods.array->items[i] = json_value(vm, JSON_OBJECT, entry);
    }
    json_object_put(vm, &map, "methods",
                    json_value(vm, JSON_ARRAY, methods));
    for (i = 0; i < type->variant_count; i++) {
        FreyaValue variant = freya_vm_map_new();
        json_object_put(vm, &variant, "name",
                        json_string_value(vm, type->variants[i].name));
        json_object_put(vm, &variant, "payload_type_name",
                        type->variants[i].payload_type_name == NULL
                            ? json_null(vm)
                            : json_string_value(
                                  vm,
                                  type->variants[i].payload_type_name));
        json_object_put(
            vm, &variant, "annotations",
            annotations_json(vm, type->variants[i].annotations,
                             type->variants[i].annotation_count));
        variants.array->items[i] = json_value(vm, JSON_OBJECT, variant);
    }
    json_object_put(vm, &map, "variants",
                    json_value(vm, JSON_ARRAY, variants));
    json_object_put(vm, &map, "supertraits",
                    string_array_json(vm, type->supertraits,
                                      type->supertrait_count));
    json_object_put(vm, &map, "implemented_traits",
                    string_array_json(vm, type->implemented_traits,
                                      type->implemented_trait_count));
    json_object_put(vm, &map, "annotations",
                    annotations_json(vm, type->annotations,
                                     type->annotation_count));
    return json_value(vm, JSON_OBJECT, map);
}

static const char *value_type_name(const FreyaValue *value,
                                   char *buffer, size_t size) {
    switch (value->kind) {
    case FREYA_TYPE_VOID: snprintf(buffer, size, "void"); break;
    case FREYA_TYPE_INTEGER: snprintf(buffer, size, "integer"); break;
    case FREYA_TYPE_FLOAT: snprintf(buffer, size, "float"); break;
    case FREYA_TYPE_I32: snprintf(buffer, size, "i32"); break;
    case FREYA_TYPE_U32: snprintf(buffer, size, "u32"); break;
    case FREYA_TYPE_U64: snprintf(buffer, size, "u64"); break;
    case FREYA_TYPE_F32: snprintf(buffer, size, "f32"); break;
    case FREYA_TYPE_CHARACTER: snprintf(buffer, size, "character"); break;
    case FREYA_TYPE_BOOLEAN: snprintf(buffer, size, "boolean"); break;
    case FREYA_TYPE_STRING: snprintf(buffer, size, "string"); break;
    case FREYA_TYPE_ARRAY:
        snprintf(buffer, size, "%sarray",
                 freya_value_is_shared(value) ? "SHARED " : "");
        break;
    case FREYA_TYPE_STRUCT:
        snprintf(buffer, size, "%s", value->struct_decl->name);
        break;
    case FREYA_TYPE_ENUM:
        snprintf(buffer, size, "%s", value->enum_decl->name);
        break;
    case FREYA_TYPE_RANGE: snprintf(buffer, size, "range"); break;
    case FREYA_TYPE_FUNCTION: snprintf(buffer, size, "function"); break;
    case FREYA_TYPE_TUPLE: snprintf(buffer, size, "tuple"); break;
    case FREYA_TYPE_ITERATOR: snprintf(buffer, size, "Iterator"); break;
    case FREYA_TYPE_MAP:
        snprintf(buffer, size, "%sMap",
                 freya_value_is_shared(value) ? "SHARED " : "");
        break;
    case FREYA_TYPE_SET:
        snprintf(buffer, size, "%sSet",
                 freya_value_is_shared(value) ? "SHARED " : "");
        break;
    case FREYA_TYPE_DYNAMIC:
        /* Concrete type name recorded at conversion. */
        snprintf(buffer, size, "%s",
                 value->array->items[2].string->data);
        break;
    case FREYA_TYPE_CELL: snprintf(buffer, size, "cell"); break;
    case FREYA_TYPE_REFERENCE:
        return value_type_name(&value->array->items[0], buffer,
                               size);
    default: snprintf(buffer, size, "unknown"); break;
    }
    return buffer;
}

/* Value to JsonValue. Returns 1 with an owned result, or 0 with an
   owned error string in *error_out. Depth-capped, so cyclic values
   fail explicitly instead of looping. */
static int value_to_json(FreyaVm *vm, const FreyaValue *value,
                         size_t depth, FreyaValue *out,
                         FreyaValue *error_out);

static int json_fail(FreyaValue *error_out, const char *message) {
    *error_out = json_string(message);
    return 0;
}

static int value_to_json(FreyaVm *vm, const FreyaValue *value,
                         size_t depth, FreyaValue *out,
                         FreyaValue *error_out) {
    size_t i;
    if (depth > REFLECT_MAX_DEPTH) {
        return json_fail(error_out,
                         "value is nested deeper than 128 (or cyclic) "
                         "and cannot be reflected to JSON");
    }
    while (value->kind == FREYA_TYPE_REFERENCE) {
        value = &value->array->items[0];
    }
    switch (value->kind) {
    case FREYA_TYPE_VOID:
        *out = json_null(vm);
        return 1;
    case FREYA_TYPE_BOOLEAN:
        *out = json_boolean_value(vm, value->boolean_value);
        return 1;
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
        *out = json_value(vm, JSON_NUMBER,
                          freya_value_float((double)value->integer_value));
        return 1;
    case FREYA_TYPE_U64:
        *out = json_value(vm, JSON_NUMBER,
                          freya_value_float((double)value->uint_value));
        return 1;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        if (!isfinite(value->float_value)) {
            return json_fail(error_out,
                             "non-finite float cannot be reflected "
                             "to JSON");
        }
        *out = json_value(vm, JSON_NUMBER,
                          freya_value_float(value->float_value));
        return 1;
    case FREYA_TYPE_CHARACTER: {
        char encoded[4];
        size_t length = freya_utf8_encode(
            (uint32_t)value->integer_value, encoded);
        *out = json_value(vm, JSON_STRING,
                          freya_value_string(encoded, length));
        return 1;
    }
    case FREYA_TYPE_STRING:
        *out = json_value(
            vm, JSON_STRING,
            freya_value_string(value->string->data,
                               value->string->length));
        return 1;
    case FREYA_TYPE_RANGE: {
        FreyaValue map = freya_vm_map_new();
        json_object_put(vm, &map, "start",
                        json_value(vm, JSON_NUMBER,
                                   freya_value_float(
                                       (double)value->range_start)));
        json_object_put(vm, &map, "END",
                        json_value(vm, JSON_NUMBER,
                                   freya_value_float(
                                       (double)value->range_end)));
        json_object_put(vm, &map, "inclusive",
                        json_boolean_value(vm, value->range_inclusive));
        *out = json_value(vm, JSON_OBJECT, map);
        return 1;
    }
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_TUPLE: {
        size_t count = value->kind == FREYA_TYPE_ARRAY
                           ? freya_array_length(value)
                           : value->tuple_length;
        FreyaValue array = freya_value_array(count);
        for (i = 0; i < count; i++) {
            const FreyaValue *item =
                value->kind == FREYA_TYPE_ARRAY
                    ? &freya_array_items(value)[i]
                    : &value->tuple_fields[i];
            if (!value_to_json(vm, item, depth + 1,
                               &array.array->items[i], error_out)) {
                freya_value_release(array);
                return 0;
            }
        }
        *out = json_value(vm, JSON_ARRAY, array);
        return 1;
    }
    case FREYA_TYPE_STRUCT: {
        const FreyaIrStructDecl *decl = value->struct_decl;
        FreyaValue map = freya_vm_map_new();
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                        i);
            FreyaValue converted;
            if (!field->is_pub) {
                continue; /* private class fields never serialize */
            }
            if (!value_to_json(vm, &value->struct_fields[i],
                               depth + 1, &converted, error_out)) {
                freya_value_release(map);
                return 0;
            }
            json_object_put(vm, &map, field->name, converted);
        }
        *out = json_value(vm, JSON_OBJECT, map);
        return 1;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaIrEnumDecl *decl = value->enum_decl;
        const FreyaIrEnumVariant *variant =
            (const FreyaIrEnumVariant *)freya_vec_get(
                &decl->variants, value->enum_variant);
        int is_option = strcmp(decl->name, "Maybe") == 0 ||
                        strncmp(decl->name, "Maybe OF ", 9) == 0;
        FreyaValue map;
        FreyaValue payload;
        FreyaValue borrowed =
            freya_value_enum_payload_borrowed(value);
        if (is_option) {
            if (value->enum_variant == 1) {
                *out = json_null(vm);
                return 1;
            }
            return value_to_json(vm, &borrowed, depth + 1, out,
                                 error_out);
        }
        map = freya_vm_map_new();
        json_object_put(vm, &map, "variant",
                        json_string_value(vm, variant->name));
        if (variant->payload != NULL) {
            if (!value_to_json(vm, &borrowed, depth + 1, &payload,
                               error_out)) {
                freya_value_release(map);
                return 0;
            }
            json_object_put(vm, &map, "payload", payload);
        }
        *out = json_value(vm, JSON_OBJECT, map);
        return 1;
    }
    case FREYA_TYPE_MAP: {
        size_t count = freya_vm_map_count(value);
        const FreyaValue *entries = freya_vm_map_entries(value);
        FreyaValue map = freya_vm_map_new_sized(count);
        for (i = 0; i < count; i++) {
            const FreyaValue *key = &entries[i * 2];
            FreyaValue converted;
            if (key->kind != FREYA_TYPE_STRING) {
                freya_value_release(map);
                return json_fail(
                    error_out,
                    "only Map OF string AND V reflects to a JSON object");
            }
            if (!value_to_json(vm, &entries[i * 2 + 1], depth + 1,
                               &converted, error_out)) {
                freya_value_release(map);
                return 0;
            }
            freya_vm_map_insert_owned(
                &map,
                freya_value_string(key->string->data,
                                   key->string->length),
                converted);
        }
        *out = json_value(vm, JSON_OBJECT, map);
        return 1;
    }
    case FREYA_TYPE_SET: {
        size_t count = freya_vm_map_count(value);
        const FreyaValue *entries = freya_vm_map_entries(value);
        FreyaValue array = freya_value_array(count);
        for (i = 0; i < count; i++) {
            if (!value_to_json(vm, &entries[i], depth + 1,
                               &array.array->items[i], error_out)) {
                freya_value_release(array);
                return 0;
            }
        }
        *out = json_value(vm, JSON_ARRAY, array);
        return 1;
    }
    case FREYA_TYPE_DYNAMIC:
        return value_to_json(vm, &value->array->items[0], depth + 1,
                             out, error_out);
    default:
        return json_fail(error_out,
                         "function, iterator, and cell values cannot be reflected to JSON");
    }
}

/* JsonValue accessors over borrowed values. */
static int json_is(const FreyaValue *value, size_t variant) {
    return value->kind == FREYA_TYPE_ENUM &&
           value->enum_variant == variant;
}

static const FreyaValue *json_object_get(const FreyaValue *value,
                                         const char *key) {
    size_t count;
    const FreyaValue *entries;
    size_t i;
    if (!json_is(value, JSON_OBJECT)) return NULL;
    {
        FreyaValue object =
            freya_value_enum_payload_borrowed(value);
        count = freya_vm_map_count(&object);
        entries = freya_vm_map_entries(&object);
    }
    for (i = 0; i < count; i++) {
        const FreyaValue *entry_key = &entries[i * 2];
        if (entry_key->kind == FREYA_TYPE_STRING &&
            strlen(key) == entry_key->string->length &&
            memcmp(entry_key->string->data, key,
                   entry_key->string->length) == 0) {
            return &entries[i * 2 + 1];
        }
    }
    return NULL;
}

static const FreyaIrStructDecl *find_struct_decl(FreyaVm *vm,
                                               const char *name) {
    size_t i;
    if (name == NULL) return NULL;
    for (i = 0; i < vm->program->struct_count; i++) {
        if (strcmp(vm->program->structs[i]->name, name) == 0) {
            return vm->program->structs[i];
        }
    }
    return NULL;
}

static const FreyaIrEnumDecl *find_enum_decl(FreyaVm *vm,
                                           const char *name) {
    size_t i;
    if (name == NULL) return NULL;
    for (i = 0; i < vm->program->enum_count; i++) {
        if (strcmp(vm->program->enums[i]->name, name) == 0) {
            return vm->program->enums[i];
        }
    }
    return NULL;
}

static int descriptor_from_type(FreyaVm *vm, const FreyaIrType *type,
                                FreyaReflectDescriptor *out,
                                FreyaValue *error_out);
static void descriptor_free(FreyaReflectDescriptor *descriptor);

static int shape_fail(FreyaValue *error_out, const char *expected) {
    char buffer[256];
    snprintf(buffer, sizeof buffer,
             "JSON value does not match the reflected type: "
             "expected %s",
             expected);
    *error_out = json_string(buffer);
    return 0;
}

/* JsonValue to a value of the descriptor type. Returns 1 with an
   owned result, or 0 with an owned error string. */
static int json_to_value(FreyaVm *vm,
                         const FreyaReflectDescriptor *descriptor,
                         const FreyaValue *json, size_t depth,
                         FreyaValue *out, FreyaValue *error_out) {
    size_t i;
    /* The JsonValue payload, borrowed: every variant payload
       is a single word and rides inline in the enum. Every
       case below checks the variant with json_is before
       reading it. */
    FreyaValue json_payload =
        json->kind == FREYA_TYPE_ENUM
            ? freya_value_enum_payload_borrowed(json)
            : freya_value_void();
    if (depth > REFLECT_MAX_DEPTH) {
        return json_fail(error_out,
                         "JSON value is nested deeper than 128");
    }
    switch (descriptor->kind) {
    case FREYA_TYPE_VOID:
        if (!json_is(json, JSON_NULL)) return shape_fail(error_out, "null");
        *out = freya_value_void();
        return 1;
    case FREYA_TYPE_BOOLEAN:
        if (!json_is(json, JSON_BOOLEAN)) return shape_fail(error_out, "boolean");
        *out = freya_value_boolean(json_payload.boolean_value);
        return 1;
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64: {
        double number;
        if (!json_is(json, JSON_NUMBER)) {
            return shape_fail(error_out, "number");
        }
        number = json_payload.float_value;
        if (!isfinite(number) || floor(number) != number) {
            return shape_fail(error_out, "integral number");
        }
        if (descriptor->kind == FREYA_TYPE_INTEGER) {
            if (number < -9223372036854775808.0 ||
                number >= 9223372036854775808.0) {
                return shape_fail(error_out, "integer in range");
            }
            *out = freya_value_integer((int64_t)number);
        } else if (descriptor->kind == FREYA_TYPE_I32) {
            if (number < -2147483648.0 || number > 2147483647.0) {
                return shape_fail(error_out, "i32 in range");
            }
            *out = freya_value_sized_integer(FREYA_TYPE_I32,
                                         (int64_t)number);
        } else if (descriptor->kind == FREYA_TYPE_U32) {
            if (number < 0.0 || number > 4294967295.0) {
                return shape_fail(error_out, "u32 in range");
            }
            *out = freya_value_sized_integer(FREYA_TYPE_U32,
                                         (int64_t)number);
        } else {
            if (number < 0.0 || number >= 18446744073709551616.0) {
                return shape_fail(error_out, "u64 in range");
            }
            *out = freya_value_u64((uint64_t)number);
        }
        return 1;
    }
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        if (!json_is(json, JSON_NUMBER)) {
            return shape_fail(error_out, "number");
        }
        *out = descriptor->kind == FREYA_TYPE_F32
                   ? freya_value_f32(
                         (float)json_payload.float_value)
                   : freya_value_float(json_payload.float_value);
        return 1;
    case FREYA_TYPE_CHARACTER: {
        uint32_t codepoint = 0;
        size_t step;
        if (!json_is(json, JSON_STRING)) {
            return shape_fail(error_out, "one-character string");
        }
        step = freya_utf8_decode(
            json_payload.string->data,
            json_payload.string->length, &codepoint);
        if (step == 0 ||
            step != json_payload.string->length) {
            return shape_fail(error_out, "one-character string");
        }
        *out = freya_value_character(codepoint);
        return 1;
    }
    case FREYA_TYPE_STRING:
        if (!json_is(json, JSON_STRING)) {
            return shape_fail(error_out, "string");
        }
        *out = freya_value_string(json_payload.string->data,
                                  json_payload.string->length);
        return 1;
    case FREYA_TYPE_RANGE: {
        const FreyaValue *start = json_object_get(json, "start");
        const FreyaValue *end = json_object_get(json, "END");
        const FreyaValue *inclusive = json_object_get(json, "inclusive");
        if (start == NULL || end == NULL || inclusive == NULL ||
            !json_is(start, JSON_NUMBER) ||
            !json_is(end, JSON_NUMBER) ||
            !json_is(inclusive, JSON_BOOLEAN)) {
            return shape_fail(error_out,
                              "range object {start, end, inclusive}");
        }
        *out = freya_value_range(
            (int64_t)freya_value_enum_payload_borrowed(start).float_value,
            (int64_t)freya_value_enum_payload_borrowed(end).float_value,
            freya_value_enum_payload_borrowed(inclusive).boolean_value);
        return 1;
    }
    case FREYA_TYPE_ARRAY: {
        const FreyaValue *items;
        FreyaValue array;
        if (!json_is(json, JSON_ARRAY) || descriptor->elem == NULL) {
            return shape_fail(error_out, "array");
        }
        items = &json_payload;
        array = freya_value_array(freya_array_length(items));
        for (i = 0; i < freya_array_length(items); i++) {
            if (!json_to_value(vm, descriptor->elem,
                               &freya_array_items(items)[i],
                               depth + 1,
                               &array.array->items[i], error_out)) {
                freya_value_release(array);
                return 0;
            }
        }
        if (descriptor->is_shared) {
            FreyaValue shared = freya_vm_container_share(&array);
            freya_value_release(array);
            array = shared;
        }
        *out = array;
        return 1;
    }
    case FREYA_TYPE_TUPLE: {
        const FreyaValue *items;
        FreyaValue tuple;
        if (!json_is(json, JSON_ARRAY) ||
            json_payload.array->length != descriptor->arg_count) {
            return shape_fail(error_out, "tuple array of exact length");
        }
        items = &json_payload;
        tuple = freya_value_tuple(descriptor->arg_count);
        for (i = 0; i < descriptor->arg_count; i++) {
            if (!json_to_value(vm, descriptor->args[i],
                               &items->array->items[i], depth + 1,
                               &tuple.tuple_fields[i], error_out)) {
                freya_value_release(tuple);
                return 0;
            }
        }
        *out = tuple;
        return 1;
    }
    case FREYA_TYPE_STRUCT: {
        const FreyaIrStructDecl *decl =
            find_struct_decl(vm, descriptor->name);
        FreyaValue result;
        size_t count;
        const FreyaValue *entries;
        if (decl == NULL) {
            return json_fail(error_out,
                             "reflected structure type is not declared "
                             "in this program");
        }
        if (!json_is(json, JSON_OBJECT)) {
            return shape_fail(error_out, "object");
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                        i);
            if (!field->is_pub) {
                char buffer[256];
                snprintf(buffer, sizeof buffer,
                         "class %s has private field '%s' and cannot be deserialized by reflection",
                         decl->name, field->name);
                *error_out = json_string(buffer);
                return 0;
            }
        }
        count = freya_vm_map_count(&json_payload);
        entries = freya_vm_map_entries(&json_payload);
        for (i = 0; i < count; i++) {
            const FreyaValue *key = &entries[i * 2];
            size_t j;
            int known = 0;
            for (j = 0; j < decl->fields.count; j++) {
                const FreyaIrStructField *field =
                    (const FreyaIrStructField *)freya_vec_get(
                        &decl->fields, j);
                if (key->kind == FREYA_TYPE_STRING &&
                    strlen(field->name) == key->string->length &&
                    memcmp(key->string->data, field->name,
                           key->string->length) == 0) {
                    known = 1;
                    break;
                }
            }
            if (!known) {
                return shape_fail(error_out,
                                  "object with only declared fields");
            }
        }
        result = freya_value_struct(decl);
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                        i);
            const FreyaValue *found = json_object_get(json, field->name);
            /* Field type descriptor: rebuild from the declaration
               type, which is concrete after monomorphization. */
            FreyaReflectDescriptor field_descriptor;
            if (found == NULL) {
                freya_value_release(result);
                return shape_fail(error_out,
                                  "object with every declared field");
            }
            memset(&field_descriptor, 0, sizeof field_descriptor);
            if (!descriptor_from_type(vm, field->type,
                                      &field_descriptor, error_out)) {
                freya_value_release(result);
                return 0;
            }
            if (!json_to_value(vm, &field_descriptor, found,
                               depth + 1, &result.struct_fields[i],
                               error_out)) {
                descriptor_free(&field_descriptor);
                freya_value_release(result);
                return 0;
            }
            descriptor_free(&field_descriptor);
            if (field->is_reference) {
                FreyaValue cell =
                    freya_value_heap(FREYA_TYPE_REFERENCE, 1);
                cell.array->items[0] = result.struct_fields[i];
                result.struct_fields[i] = cell;
            }
        }
        *out = result;
        return 1;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaIrEnumDecl *decl = find_enum_decl(vm, descriptor->name);
        const FreyaValue *variant_name;
        size_t variant_index;
        int is_option;
        if (decl == NULL) {
            return json_fail(error_out,
                             "reflected enumeration type is not declared "
                             "in this program");
        }
        is_option = strcmp(decl->name, "Maybe") == 0 ||
                    strncmp(decl->name, "Maybe OF ", 9) == 0;
        if (is_option) {
            FreyaValue payload;
            if (json_is(json, JSON_NULL)) {
                *out = freya_value_enum(decl, 1, freya_value_void());
                return 1;
            }
            if (descriptor->arg_count != 1 ||
                !json_to_value(vm, descriptor->args[0], json,
                               depth + 1, &payload, error_out)) {
                if (descriptor->arg_count != 1) {
                    return shape_fail(error_out, "Maybe payload");
                }
                return 0;
            }
            *out = freya_value_enum(decl, 0, payload);
            return 1;
        }
        variant_name = json_object_get(json, "variant");
        if (variant_name == NULL ||
            !json_is(variant_name, JSON_STRING)) {
            return shape_fail(error_out,
                              "enumeration object {variant, payload}");
        }
        variant_index = decl->variants.count;
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaIrEnumVariant *variant =
                (const FreyaIrEnumVariant *)freya_vec_get(
                    &decl->variants, i);
            if (strlen(variant->name) ==
                    freya_value_enum_payload_borrowed(variant_name).string->length &&
                memcmp(freya_value_enum_payload_borrowed(variant_name).string->data,
                       variant->name,
                       freya_value_enum_payload_borrowed(variant_name).string->length) ==
                    0) {
                variant_index = i;
                break;
            }
        }
        if (variant_index == decl->variants.count) {
            return shape_fail(error_out, "declared enumeration variant");
        }
        {
            const FreyaIrEnumVariant *variant =
                (const FreyaIrEnumVariant *)freya_vec_get(
                    &decl->variants, variant_index);
            const FreyaValue *payload_json =
                json_object_get(json, "payload");
            FreyaValue payload = freya_value_void();
            if (variant->payload != NULL) {
                FreyaReflectDescriptor payload_descriptor;
                if (payload_json == NULL) {
                    return shape_fail(error_out, "enumeration payload");
                }
                memset(&payload_descriptor, 0,
                       sizeof payload_descriptor);
                if (!descriptor_from_type(vm, variant->payload,
                                          &payload_descriptor,
                                          error_out)) {
                    return 0;
                }
                if (!json_to_value(vm, &payload_descriptor,
                                   payload_json, depth + 1, &payload,
                                   error_out)) {
                    descriptor_free(&payload_descriptor);
                    return 0;
                }
                descriptor_free(&payload_descriptor);
            } else if (payload_json != NULL) {
                return shape_fail(error_out,
                                  "unit variant without payload");
            }
            *out = freya_value_enum(decl, variant_index, payload);
            return 1;
        }
    }
    case FREYA_TYPE_MAP: {
        FreyaValue map;
        size_t count;
        const FreyaValue *entries;
        if (descriptor->arg_count != 2 ||
            descriptor->args[0]->kind != FREYA_TYPE_STRING) {
            return json_fail(error_out,
                             "only Map OF string AND V deserializes from library "
                             "a JSON object");
        }
        if (!json_is(json, JSON_OBJECT)) {
            return shape_fail(error_out, "object");
        }
        count = freya_vm_map_count(&json_payload);
        map = freya_vm_map_new_sized(count);
        entries = freya_vm_map_entries(&json_payload);
        for (i = 0; i < count; i++) {
            FreyaValue converted;
            if (!json_to_value(vm, descriptor->args[1],
                               &entries[i * 2 + 1], depth + 1,
                               &converted, error_out)) {
                freya_value_release(map);
                return 0;
            }
            freya_vm_map_insert_owned(
                &map, freya_value_retain(entries[i * 2]), converted);
        }
        if (descriptor->is_shared) {
            map.value_aux = FREYA_VALUE_SHARED;
        }
        *out = map;
        return 1;
    }
    case FREYA_TYPE_SET: {
        FreyaValue set;
        const FreyaValue *items;
        if (descriptor->arg_count != 1) {
            return json_fail(error_out, "malformed Set descriptor");
        }
        if (!json_is(json, JSON_ARRAY)) {
            return shape_fail(error_out, "array");
        }
        items = &json_payload;
        set = freya_vm_set_new_sized(freya_array_length(items));
        for (i = 0; i < freya_array_length(items); i++) {
            FreyaValue converted;
            if (!json_to_value(vm, descriptor->args[0],
                               &freya_array_items(items)[i],
                               depth + 1,
                               &converted, error_out)) {
                freya_value_release(set);
                return 0;
            }
            freya_vm_set_insert_owned(&set, converted);
        }
        if (descriptor->is_shared) {
            set.value_aux = FREYA_VALUE_SHARED;
        }
        *out = set;
        return 1;
    }
    default:
        return json_fail(error_out,
                         "dynamic, function, iterator, and type "
                         "parameter values cannot be deserialized "
                         "by reflection");
    }
}

/* Malloc-owned descriptor tree from a declaration type (concrete
   after monomorphization), for struct field and enum payload
   conversion. Freed with descriptor_free. */
static int descriptor_from_type(FreyaVm *vm, const FreyaIrType *type,
                                FreyaReflectDescriptor *out,
                                FreyaValue *error_out) {
    size_t i;
    (void)vm;
    memset(out, 0, sizeof *out);
    if (type == NULL) {
        out->kind = FREYA_TYPE_VOID;
        return 1;
    }
    out->kind = type->kind;
    out->is_shared = type->is_shared;
    out->name = type->struct_name;
    if (type->elem != NULL) {
        out->elem = (FreyaReflectDescriptor *)malloc(sizeof *out->elem);
        if (out->elem == NULL ||
            !descriptor_from_type(vm, type->elem, out->elem,
                                  error_out)) {
            return json_fail(error_out, "out of memory");
        }
    }
    if (type->type_args.count > 0 || type->params.count > 0) {
        const FreyaVec *source = type->type_args.count > 0
                                     ? &type->type_args
                                     : &type->params;
        out->arg_count = source->count;
        out->args = (FreyaReflectDescriptor **)calloc(
            out->arg_count, sizeof *out->args);
        if (out->args == NULL) {
            return json_fail(error_out, "out of memory");
        }
        for (i = 0; i < source->count; i++) {
            out->args[i] =
                (FreyaReflectDescriptor *)malloc(sizeof *out->args[i]);
            if (out->args[i] == NULL ||
                !descriptor_from_type(
                    vm,
                    *(FreyaIrType *const *)freya_vec_get(source, i),
                    out->args[i], error_out)) {
                return 0;
            }
        }
    }
    if (type->return_type != NULL) {
        out->return_type =
            (FreyaReflectDescriptor *)malloc(sizeof *out->return_type);
        if (out->return_type == NULL ||
            !descriptor_from_type(vm, type->return_type,
                                  out->return_type, error_out)) {
            return json_fail(error_out, "out of memory");
        }
    }
    return 1;
}

static void descriptor_free(FreyaReflectDescriptor *descriptor) {
    size_t i;
    if (descriptor == NULL) return;
    if (descriptor->elem != NULL) {
        descriptor_free(descriptor->elem);
        free(descriptor->elem);
    }
    for (i = 0; i < descriptor->arg_count; i++) {
        descriptor_free(descriptor->args[i]);
        free(descriptor->args[i]);
    }
    free(descriptor->args);
    if (descriptor->return_type != NULL) {
        descriptor_free(descriptor->return_type);
        free(descriptor->return_type);
    }
    memset(descriptor, 0, sizeof *descriptor);
}

/* Descriptor from a rendered type name, for converting dynamic call
   arguments by the registry signature. Handles the names
   freya_type_name produces: scalars, string, Name OF args,
   ARRAY OF Name, Map OF K TO V, Set OF T, Maybe OF T,
   DYNAMIC Trait, (tuple), Function(IMMUTABLE VALUE ...) RETURNS IMMUTABLE VALUE T
   (rejected later), Iterator OF T (rejected later). The name buffer
   is copied into malloc memory owned by the descriptor tree root
   through name_storage. */
typedef struct {
    const char *text;
    size_t pos;
    char *storage;
    size_t storage_used;
    size_t storage_capacity;
} TypeNameParser;

static char *parser_copy(TypeNameParser *parser, const char *start,
                         size_t length) {
    char *copy;
    if (parser->storage_used + length + 1 >
        parser->storage_capacity) {
        return NULL;
    }
    copy = parser->storage + parser->storage_used;
    memcpy(copy, start, length);
    copy[length] = '\0';
    parser->storage_used += length + 1;
    return copy;
}

static void parser_skip(TypeNameParser *parser) {
    while (parser->text[parser->pos] == ' ') parser->pos++;
}

static int descriptor_from_name(TypeNameParser *parser,
                                FreyaReflectDescriptor *out);

static int descriptor_list_from_name(TypeNameParser *parser,
                                     FreyaReflectDescriptor *out,
                                     char close) {
    size_t capacity = 0;
    for (;;) {
        FreyaReflectDescriptor *arg;
        parser_skip(parser);
        if (parser->text[parser->pos] == close) {
            parser->pos++;
            return 1;
        }
        if (out->arg_count == capacity) {
            capacity = capacity == 0 ? 4 : capacity * 2;
            out->args = (FreyaReflectDescriptor **)realloc(
                out->args, capacity * sizeof *out->args);
            if (out->args == NULL) return 0;
        }
        arg = (FreyaReflectDescriptor *)calloc(1, sizeof *arg);
        if (arg == NULL) return 0;
        out->args[out->arg_count++] = arg;
        if (!descriptor_from_name(parser, arg)) return 0;
        parser_skip(parser);
        if (parser->text[parser->pos] == ',') {
            parser->pos++;
            continue;
        }
        if (close == 0 &&
            strncmp(parser->text + parser->pos, "AND ", 4) == 0) {
            parser->pos += 4;
            continue;
        }
        if (close == 0 &&
            strncmp(parser->text + parser->pos, "TO ", 3) == 0) {
            parser->pos += 3;
            continue;
        }
        if (close != 0 && parser->text[parser->pos] == close) {
            parser->pos++;
            return 1;
        }
        if (close == 0) {
            return 1;
        }
        return 0;
    }
}

static int descriptor_from_name(TypeNameParser *parser,
                                FreyaReflectDescriptor *out) {
    const char *start;
    size_t length;
    static const struct {
        const char *name;
        FreyaTypeKind kind;
    } scalars[] = {
        {"void", FREYA_TYPE_VOID},   {"integer", FREYA_TYPE_INTEGER},
        {"float", FREYA_TYPE_FLOAT}, {"i32", FREYA_TYPE_I32},
        {"u32", FREYA_TYPE_U32},     {"u64", FREYA_TYPE_U64},
        {"f32", FREYA_TYPE_F32},     {"character", FREYA_TYPE_CHARACTER},
        {"boolean", FREYA_TYPE_BOOLEAN},   {"string", FREYA_TYPE_STRING},
        {"range", FREYA_TYPE_RANGE},
    };
    size_t i;
    memset(out, 0, sizeof *out);
    parser_skip(parser);
    if (strncmp(parser->text + parser->pos, "SHARED ", 7) == 0) {
        parser->pos += 7;
        if (!descriptor_from_name(parser, out)) return 0;
        if (out->kind != FREYA_TYPE_ARRAY &&
            out->kind != FREYA_TYPE_MAP &&
            out->kind != FREYA_TYPE_SET &&
            out->kind != FREYA_TYPE_DYNAMIC) {
            return 0;
        }
        out->is_shared = 1;
        return 1;
    }
    if (parser->text[parser->pos] == '(' &&
        strncmp(parser->text + parser->pos + 1, "SHARED ", 7) == 0) {
        /* A parenthesized nested form, as in
           ARRAY OF (SHARED Map OF string TO integer). */
        parser->pos++;
        if (!descriptor_from_name(parser, out)) return 0;
        parser_skip(parser);
        if (parser->text[parser->pos] != ')') return 0;
        parser->pos++;
        return 1;
    }
    if (strncmp(parser->text + parser->pos, "ARRAY OF ", 9) == 0) {
        FreyaReflectDescriptor *elem =
            (FreyaReflectDescriptor *)calloc(1, sizeof *elem);
        if (elem == NULL) return 0;
        parser->pos += 9;
        if (!descriptor_from_name(parser, elem)) return 0;
        out->kind = FREYA_TYPE_ARRAY;
        out->elem = elem;
        return 1;
    }
    if (strncmp(parser->text + parser->pos, "DYNAMIC ", 8) == 0) {
        parser->pos += 8;
        if (!descriptor_from_name(parser, out)) return 0;
        out->kind = FREYA_TYPE_DYNAMIC;
        out->is_shared = 1;
        return 1;
    }
    if (parser->text[parser->pos] == '(') {
        parser->pos++;
        out->kind = FREYA_TYPE_TUPLE;
        if (!descriptor_list_from_name(parser, out, ')')) return 0;
    } else {
        start = parser->text + parser->pos;
        while (parser->text[parser->pos] != '\0' &&
               parser->text[parser->pos] != ',' &&
               parser->text[parser->pos] != ')' &&
               parser->text[parser->pos] != ' ') {
            parser->pos++;
        }
        length = (size_t)(parser->text + parser->pos - start);
        if (length == 0) return 0;
        out->name = parser_copy(parser, start, length);
        if (out->name == NULL) return 0;
        out->kind = FREYA_TYPE_STRUCT;
        for (i = 0; i < sizeof scalars / sizeof scalars[0]; i++) {
            if (strlen(scalars[i].name) == length &&
                strncmp(start, scalars[i].name, length) == 0) {
                out->kind = scalars[i].kind;
                break;
            }
        }
        if (length == 3 && strncmp(start, "Map", 3) == 0) {
            out->kind = FREYA_TYPE_MAP;
        } else if (length == 3 && strncmp(start, "Set", 3) == 0) {
            out->kind = FREYA_TYPE_SET;
        } else if (length == 8 &&
                   strncmp(start, "Iterator", 8) == 0) {
            out->kind = FREYA_TYPE_ITERATOR;
        }
        parser_skip(parser);
        if (strncmp(parser->text + parser->pos, "OF ", 3) == 0) {
            parser->pos += 3;
            if (!descriptor_list_from_name(parser, out, 0)) {
                return 0;
            }
            if (out->kind == FREYA_TYPE_STRUCT) {
                /* Generic name as the instantiation registry name:
                   rebuild "Name OF arg AND ..." from the span. */
                out->name = parser_copy(
                    parser, start,
                    (size_t)(parser->text + parser->pos - start));
                if (out->name == NULL) return 0;
                /* Enum or struct is decided by lookup at use. */
                out->kind = FREYA_TYPE_ENUM;
            }
        }
    }
    return 1;
}

/* A generic rendered name may be a struct or an enum; resolve the
   descriptor kind against the compiled declarations. */
static void descriptor_resolve(FreyaVm *vm,
                               FreyaReflectDescriptor *descriptor) {
    size_t i;
    if (descriptor == NULL) return;
    if (descriptor->kind == FREYA_TYPE_ENUM &&
        find_enum_decl(vm, descriptor->name) == NULL &&
        find_struct_decl(vm, descriptor->name) != NULL) {
        descriptor->kind = FREYA_TYPE_STRUCT;
    }
    if (descriptor->kind == FREYA_TYPE_STRUCT &&
        find_struct_decl(vm, descriptor->name) == NULL &&
        find_enum_decl(vm, descriptor->name) != NULL) {
        descriptor->kind = FREYA_TYPE_ENUM;
    }
    descriptor_resolve(vm, descriptor->elem);
    for (i = 0; i < descriptor->arg_count; i++) {
        descriptor_resolve(vm, descriptor->args[i]);
    }
    descriptor_resolve(vm, descriptor->return_type);
}

static int descriptor_parse(FreyaVm *vm, const char *name,
                            FreyaReflectDescriptor *out,
                            char **storage_out) {
    TypeNameParser parser;
    memset(&parser, 0, sizeof parser);
    parser.text = name;
    parser.storage_capacity = strlen(name) * 2 + 64;
    parser.storage = (char *)malloc(parser.storage_capacity);
    if (parser.storage == NULL) return 0;
    if (!descriptor_from_name(&parser, out)) {
        descriptor_free(out);
        free(parser.storage);
        return 0;
    }
    descriptor_resolve(vm, out);
    *storage_out = parser.storage;
    return 1;
}

/* Flattened trait methods in vtable order: supertrait methods
   first (closure order), then the trait's own. Mirrors the
   checker's dynamic method flattening. */
typedef struct {
    const FreyaReflectMethod *method;
    size_t slot;
} DynamicMethodEntry;

static size_t dynamic_methods(FreyaVm *vm, const FreyaReflectType *trait,
                          DynamicMethodEntry *entries, size_t capacity,
                          size_t slot, int depth) {
    size_t i;
    if (trait == NULL || depth > 64) return slot;
    for (i = 0; i < trait->supertrait_count; i++) {
        const char *super_name = trait->supertraits[i];
        const char *angle = strstr(super_name, " OF ");
        size_t length = angle == NULL ? strlen(super_name)
                                      : (size_t)(angle - super_name);
        const FreyaReflectType *super =
            reflect_lookup(vm, super_name, length);
        slot = dynamic_methods(vm, super, entries, capacity, slot,
                           depth + 1);
    }
    for (i = 0; i < trait->method_count; i++) {
        size_t j;
        int duplicate = 0;
        for (j = 0; j < slot && j < capacity; j++) {
            if (entries[j].method->declaring_trait != NULL &&
                trait->name != NULL &&
                strcmp(entries[j].method->declaring_trait,
                       trait->name) == 0 &&
                strcmp(entries[j].method->name,
                       trait->methods[i].name) == 0) {
                duplicate = 1;
                break;
            }
        }
        if (duplicate) continue;
        if (slot < capacity) {
            entries[slot].method = &trait->methods[i];
            entries[slot].slot = slot;
        }
        slot++;
    }
    return slot;
}

static FreyaValue reflect_call_dynamic(FreyaVm *vm, FreyaValue dynamic,
                                   FreyaValue name_value,
                                   FreyaValue args_json,
                                   size_t enum_index, FreyaSpan span) {
    const FreyaReflectType *trait;
    DynamicMethodEntry entries[256];
    size_t count;
    size_t i;
    const DynamicMethodEntry *found = NULL;
    FreyaValue *call_args = NULL;
    FreyaValue result;
    FreyaValue converted;
    FreyaValue error;
    if (dynamic.kind != FREYA_TYPE_DYNAMIC) {
        freya_value_release(dynamic);
        freya_value_release(name_value);
        freya_value_release(args_json);
        return result_error(vm, enum_index,
                            "reflect_call_dynamic expects a dynamic trait "
                            "object as its first argument");
    }
    trait = reflect_lookup(vm, dynamic.array->items[1].string->data,
                           dynamic.array->items[1].string->length);
    if (trait == NULL) {
        freya_value_release(dynamic);
        freya_value_release(name_value);
        freya_value_release(args_json);
        return result_error(vm, enum_index,
                            "dynamic trait is not in the reflection "
                            "registry");
    }
    count = dynamic_methods(vm, trait, entries, 256, 0, 0);
    if (count > 256) count = 256;
    for (i = 0; i < count; i++) {
        if (strlen(entries[i].method->name) ==
                name_value.string->length &&
            memcmp(entries[i].method->name, name_value.string->data,
                   name_value.string->length) == 0) {
            found = &entries[i];
            break;
        }
    }
    if (found == NULL) {
        char buffer[512];
        snprintf(buffer, sizeof buffer,
                 "trait %s has no method '%.*s' to call by name",
                 trait->name, (int)name_value.string->length,
                 name_value.string->data);
        freya_value_release(dynamic);
        freya_value_release(name_value);
        freya_value_release(args_json);
        return result_error(vm, enum_index, buffer);
    }
    if (args_json.array->length != found->method->param_count) {
        char buffer[256];
        snprintf(buffer, sizeof buffer,
                 "method '%s' expects %zu argument(s), found %zu",
                 found->method->name, found->method->param_count,
                 args_json.array->length);
        freya_value_release(dynamic);
        freya_value_release(name_value);
        freya_value_release(args_json);
        return result_error(vm, enum_index, buffer);
    }
    if (found->method->param_count > 0) {
        call_args = (FreyaValue *)freya_vm_xrealloc(
            NULL, found->method->param_count * sizeof *call_args);
        for (i = 0; i < found->method->param_count; i++) {
            call_args[i] = freya_value_void();
        }
    }
    for (i = 0; i < found->method->param_count; i++) {
        FreyaReflectDescriptor descriptor;
        char *storage = NULL;
        int ok;
        memset(&descriptor, 0, sizeof descriptor);
        if (!descriptor_parse(vm,
                              found->method->param_type_names[i],
                              &descriptor, &storage)) {
            size_t j;
            for (j = 0; j < i; j++) freya_value_release(call_args[j]);
            free(call_args);
            freya_value_release(dynamic);
            freya_value_release(name_value);
            freya_value_release(args_json);
            return result_errorf(
                vm, enum_index,
                "cannot convert argument of type '%s' for method "
                "'%s' by reflection",
                found->method->param_type_names[i],
                found->method->name);
        }
        ok = json_to_value(vm, &descriptor,
                           &args_json.array->items[i], 0,
                           &call_args[i], &error);
        descriptor_free(&descriptor);
        free(storage);
        if (!ok) {
            size_t j;
            for (j = 0; j < i; j++) freya_value_release(call_args[j]);
            free(call_args);
            freya_value_release(dynamic);
            freya_value_release(name_value);
            freya_value_release(args_json);
            result = result_json(vm, enum_index, 0, error);
            return result;
        }
    }
    freya_value_release(name_value);
    freya_value_release(args_json);
    result = freya_vm_dynamic_call_value(vm, dynamic, found->slot, call_args,
                                     found->method->param_count,
                                     found->method->mutable_self, span);
    free(call_args);
    if (vm->failed) {
        freya_value_release(result);
        return result_error(vm, enum_index,
                            "dynamic method call failed");
    }
    if (!value_to_json(vm, &result, 0, &converted, &error)) {
        freya_value_release(result);
        return result_json(vm, enum_index, 0, error);
    }
    freya_value_release(result);
    return result_json(vm, enum_index, 1, converted);
}

FreyaValue freya_vm_reflect_call(FreyaVm *vm, FreyaStdFn id,
                                FreyaValue *args, size_t argc,
                                size_t enum_index, FreyaSpan span) {
    size_t i;
    (void)argc;
    switch (id) {
    case FREYA_STD_REFLECT_TYPE_NAMES: {
        FreyaValue array =
            freya_value_array(vm->program->reflect_type_count);
        for (i = 0; i < vm->program->reflect_type_count; i++) {
            array.array->items[i] =
                json_string(vm->program->reflect_types[i].name);
        }
        return array;
    }
    case FREYA_STD_REFLECT_TYPE_INFO: {
        const FreyaReflectType *type = reflect_lookup(
            vm, args[0].string->data, args[0].string->length);
        FreyaValue result = type == NULL
                                ? json_null(vm)
                                : type_info_json(vm, type);
        freya_value_release(args[0]);
        return result;
    }
    case FREYA_STD_REFLECT_TYPE_NAME: {
        char buffer[512];
        FreyaValue result =
            json_string(value_type_name(&args[0], buffer,
                                        sizeof buffer));
        freya_value_release(args[0]);
        return result;
    }
    case FREYA_STD_REFLECT_GET_FIELD: {
        FreyaValue value = args[0];
        FreyaValue name = args[1];
        const FreyaIrStructDecl *decl;
        FreyaValue converted;
        FreyaValue error;
        if (value.kind == FREYA_TYPE_DYNAMIC) {
            freya_value_release(value);
            freya_value_release(name);
            return result_error(vm, enum_index,
                                "dynamic values expose trait methods "
                                "only; fields are not reflected");
        }
        if (value.kind != FREYA_TYPE_STRUCT) {
            char buffer[512];
            char type_name[256];
            snprintf(buffer, sizeof buffer,
                     "value of type %s has no reflected fields",
                     value_type_name(&value, type_name,
                                     sizeof type_name));
            freya_value_release(value);
            freya_value_release(name);
            return result_error(vm, enum_index, buffer);
        }
        decl = value.struct_decl;
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                        i);
            if (strlen(field->name) == name.string->length &&
                memcmp(field->name, name.string->data,
                       name.string->length) == 0) {
                if (!field->is_pub) {
                    char buffer[512];
                    snprintf(buffer, sizeof buffer,
                             "field '%s' of class %s is private; "
                             "reflection does not bypass visibility",
                             field->name, decl->name);
                    freya_value_release(value);
                    freya_value_release(name);
                    return result_error(vm, enum_index, buffer);
                }
                if (!value_to_json(vm, &value.struct_fields[i], 0,
                                   &converted, &error)) {
                    freya_value_release(value);
                    freya_value_release(name);
                    return result_json(vm, enum_index, 0, error);
                }
                freya_value_release(value);
                freya_value_release(name);
                return result_json(vm, enum_index, 1, converted);
            }
        }
        {
            char buffer[512];
            snprintf(buffer, sizeof buffer,
                     "type %s has no field '%.*s'", decl->name,
                     (int)name.string->length, name.string->data);
            freya_value_release(value);
            freya_value_release(name);
            return result_error(vm, enum_index, buffer);
        }
    }
    case FREYA_STD_REFLECT_CALL_DYNAMIC:
        return reflect_call_dynamic(vm, args[0], args[1], args[2],
                                enum_index, span);
    case FREYA_STD_REFLECT_TO_JSON: {
        FreyaValue converted;
        FreyaValue error;
        int ok = value_to_json(vm, &args[0], 0, &converted, &error);
        freya_value_release(args[0]);
        return result_json(vm, enum_index, ok,
                           ok ? converted : error);
    }
    case FREYA_STD_REFLECT_FROM_JSON: {
        const FreyaReflectDescriptor *descriptor =
            enum_index < vm->program->reflect_descriptor_count
                ? vm->program->reflect_descriptors[enum_index]
                : NULL;
        FreyaValue converted;
        FreyaValue error;
        int ok;
        if (descriptor == NULL) {
            freya_value_release(args[0]);
            return freya_value_void();
        }
        ok = json_to_value(vm, descriptor, &args[0], 0, &converted,
                           &error);
        freya_value_release(args[0]);
        return freya_value_enum(
            vm->program->enums[descriptor->result_enum_index],
            ok ? 0 : 1, ok ? converted : error);
    }
    default:
        for (i = 0; i < argc; i++) freya_value_release(args[i]);
        return freya_value_void();
    }
}
