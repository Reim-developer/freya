#include <Freya.h>

#include <stdlib.h>
#include <string.h>

#include "freya/checker.h"
#include "freya/cpp_codegen.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/jit.h"
#include "freya/lexer.h"
#include "freya/loader.h"
#include "freya/parser.h"
#include "freya/value.h"
#include "freya/vm.h"

/* Embedding implementation. See Freya.h for the contract.
 *
 * Native registrations become is_host function declarations
 * appended to the loaded program before checking, so Freya
 * calls them by name with full type checking; a source host
 * declaration of the same name and signature is satisfied by
 * the registration instead of duplicated. The VM dispatches
 * to the host table built here. A memory-cap breach unwinds
 * to the call boundary, releases the call heap, and leaves
 * the VM usable. */

typedef struct {
    char *name;
    FreyaEmbedKind *param_kinds;
    size_t param_count;
    FreyaEmbedKind return_kind;
    char *signature; /* typed registration, or NULL */
    FreyaEmbedVm *owner;
    const FreyaType *fn_type; /* synthesized at load */
    const FreyaIrType *ir_return_type; /* compiled host decl */
    FreyaEmbedNative callback;
    void *userdata;
} NativeRegistration;

struct FreyaEmbedVm {
    FreyaEmbedConfig config;
    int has_config;
    NativeRegistration *natives;
    size_t native_count;
    size_t native_capacity;
    FreyaArena *arena;
    FreyaCompiledProgram *compiled;
    char *source_name;
    char *source_text; /* retained for eval */
    char error[1024];

};

static char *duplicate_text(const char *text) {
    size_t length = strlen(text) + 1;
    char *copy = (char *)malloc(length);
    if (copy == NULL) {
        exit(1); /* allocation failure, as elsewhere */
    }
    memcpy(copy, text, length);
    return copy;
}

static FreyaEmbedStatus set_error(FreyaEmbedVm *vm,
                                  const char *message) {
    snprintf(vm->error, sizeof vm->error, "%s", message);
    return FREYA_EMBED_ERROR;
}

static FreyaEmbedStatus set_diag_error(FreyaEmbedVm *vm,
                                       FreyaDiagList *diags,
                                       const char *fallback) {
    if (diags->items.count > 0) {
        FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
            &diags->items, diags->items.count - 1);
        if (diag->file != NULL) {
            snprintf(vm->error, sizeof vm->error, "%s:%zu:%zu: %s",
                     diag->file, diag->span.line, diag->span.column,
                     diag->message);
        } else {
            snprintf(vm->error, sizeof vm->error, "%zu:%zu: %s",
                     diag->span.line, diag->span.column,
                     diag->message);
        }
    } else {
        snprintf(vm->error, sizeof vm->error, "%s", fallback);
    }
    return FREYA_EMBED_ERROR;
}

FreyaEmbedVm *freya_embed_create(const FreyaEmbedConfig *config) {
    FreyaEmbedVm *vm = (FreyaEmbedVm *)calloc(1, sizeof *vm);
    if (vm == NULL) {
        return NULL;
    }
    if (config != NULL) {
        vm->config = *config;
        vm->has_config = 1;
    } else {
        vm->config.capabilities = FREYA_EMBED_CAP_ALL;
        vm->config.jit_enabled = 1;
    }
    return vm;
}

void freya_embed_destroy(FreyaEmbedVm *vm) {
    size_t i;
    if (vm == NULL) {
        return;
    }
    if (vm->compiled != NULL) {
        freya_compiled_program_free(vm->compiled);
    }
    if (vm->arena != NULL) {
        freya_arena_free(vm->arena);
    }
    for (i = 0; i < vm->native_count; i++) {
        free(vm->natives[i].name);
        free(vm->natives[i].param_kinds);
        free(vm->natives[i].signature);
    }
    free(vm->natives);
    free(vm->source_name);
    free(vm->source_text);
    free(vm);
}

const char *freya_embed_version(void) {
    return "0.2.0";
}

const char *freya_embed_last_error(const FreyaEmbedVm *vm) {
    return vm == NULL ? "" : vm->error;
}

FreyaEmbedStatus freya_embed_register_native(
    FreyaEmbedVm *vm, const char *name,
    const FreyaEmbedKind *param_kinds, size_t param_count,
    FreyaEmbedKind return_kind, FreyaEmbedNative callback,
    void *userdata) {
    NativeRegistration *registration;
    size_t i;
    if (vm == NULL || name == NULL || callback == NULL ||
        param_count > 16) {
        return FREYA_EMBED_ERROR;
    }
    if (vm->compiled != NULL) {
        return set_error(vm, "register native functions before "
                             "loading source");
    }
    for (i = 0; i < vm->native_count; i++) {
        if (strcmp(vm->natives[i].name, name) == 0) {
            return set_error(vm, "native function name is already "
                                 "registered");
        }
    }
    if (vm->native_count == vm->native_capacity) {
        vm->native_capacity =
            vm->native_capacity == 0 ? 8 : vm->native_capacity * 2;
        vm->natives = (NativeRegistration *)realloc(
            vm->natives, vm->native_capacity * sizeof *vm->natives);
        if (vm->natives == NULL) {
            exit(1);
        }
    }
    registration = &vm->natives[vm->native_count++];
    memset(registration, 0, sizeof *registration);
    registration->name = duplicate_text(name);
    registration->param_count = param_count;
    registration->param_kinds = NULL;
    if (param_count > 0) {
        registration->param_kinds = (FreyaEmbedKind *)malloc(
            param_count * sizeof *registration->param_kinds);
        if (registration->param_kinds == NULL) {
            exit(1);
        }
        memcpy(registration->param_kinds, param_kinds,
               param_count * sizeof *registration->param_kinds);
    }
    registration->return_kind = return_kind;
    registration->callback = callback;
    registration->userdata = userdata;
    return FREYA_EMBED_OK;
}


/* Value-tree conversion. embed_to_value checks the tree
   against the declared Freya type; value_to_embed builds an
   owned tree from a Freya value. Depth is bounded so a
   cyclic host tree is an error, not a stack overflow. */
static const FreyaIrStructDecl *find_struct_decl(
    const FreyaCompiledProgram *compiled,
    const FreyaIrType *type) {
    size_t i;
    char mangled[512];
    if (compiled == NULL || type == NULL ||
        type->struct_name == NULL) {
        return NULL;
    }
    for (i = 0; i < compiled->struct_count; i++) {
        if (strcmp(compiled->structs[i]->name,
                   type->struct_name) == 0) {
            return compiled->structs[i];
        }
    }
    /* A substituted generic type may carry the bare
       declaration name with concrete type arguments where the
       monomorphized declaration is named Box<int>. */
    if (type->type_args.count == 0) return NULL;
    freya_ir_type_mangled_name(type, mangled, sizeof mangled);
    for (i = 0; i < compiled->struct_count; i++) {
        if (strcmp(compiled->structs[i]->name, mangled) == 0) {
            return compiled->structs[i];
        }
    }
    return NULL;
}

static const FreyaIrEnumDecl *find_enum_decl(
    const FreyaCompiledProgram *compiled,
    const FreyaIrType *type) {
    size_t i;
    char mangled[512];
    if (compiled == NULL || type == NULL ||
        type->struct_name == NULL) {
        return NULL;
    }
    for (i = 0; i < compiled->enum_count; i++) {
        if (strcmp(compiled->enums[i]->name,
                   type->struct_name) == 0) {
            return compiled->enums[i];
        }
    }
    if (type->type_args.count == 0) return NULL;
    freya_ir_type_mangled_name(type, mangled, sizeof mangled);
    for (i = 0; i < compiled->enum_count; i++) {
        if (strcmp(compiled->enums[i]->name, mangled) == 0) {
            return compiled->enums[i];
        }
    }
    return NULL;
}

static int embed_to_value(FreyaEmbedVm *vm,
                          const FreyaEmbedValue *embed,
                          const FreyaIrType *type, int depth,
                          FreyaValue *out) {
    size_t i;
    if (depth > 64) {
        set_error(vm, "embed value tree is nested too deeply");
        return 0;
    }
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        *out = freya_value_void();
        return 1;
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHAR:
        if (embed->kind != FREYA_EMBED_INT) break;
        *out = type->kind == FREYA_TYPE_INT
                   ? freya_value_int(embed->int_value)
                   : freya_value_sized_int(type->kind,
                                           embed->int_value);
        return 1;
    case FREYA_TYPE_U64:
        if (embed->kind != FREYA_EMBED_INT) break;
        *out = freya_value_u64((uint64_t)embed->int_value);
        return 1;
    case FREYA_TYPE_FLOAT:
        if (embed->kind != FREYA_EMBED_FLOAT) break;
        *out = freya_value_float(embed->float_value);
        return 1;
    case FREYA_TYPE_F32:
        if (embed->kind != FREYA_EMBED_FLOAT) break;
        *out = freya_value_f32((float)embed->float_value);
        return 1;
    case FREYA_TYPE_BOOL:
        if (embed->kind != FREYA_EMBED_BOOL) break;
        *out = freya_value_bool(embed->bool_value);
        return 1;
    case FREYA_TYPE_STRING:
        if (embed->kind != FREYA_EMBED_STRING) break;
        *out = freya_value_string(
            embed->string_value == NULL ? "" : embed->string_value,
            embed->string_value == NULL
                ? 0
                : strlen(embed->string_value));
        return 1;
    case FREYA_TYPE_ARRAY: {
        FreyaValue array;
        if (embed->kind != FREYA_EMBED_ARRAY) break;
        array = freya_value_array(embed->count);
        for (i = 0; i < embed->count; i++) {
            if (!embed_to_value(vm, &embed->items[i], type->elem,
                                depth + 1, &array.array->items[i])) {
                freya_value_release(array);
                return 0;
            }
        }
        *out = array;
        return 1;
    }
    case FREYA_TYPE_TUPLE: {
        FreyaValue tuple;
        if (embed->kind != FREYA_EMBED_TUPLE ||
            embed->count != type->params.count) break;
        tuple = freya_value_tuple(embed->count);
        for (i = 0; i < embed->count; i++) {
            const FreyaIrType *elem =
                *(FreyaIrType *const *)freya_vec_get(&type->params,
                                                   i);
            if (!embed_to_value(vm, &embed->items[i], elem,
                                depth + 1, &tuple.tuple_fields[i])) {
                freya_value_release(tuple);
                return 0;
            }
        }
        *out = tuple;
        return 1;
    }
    case FREYA_TYPE_MAP: {
        FreyaValue map;
        const FreyaIrType *key_type;
        const FreyaIrType *value_type;
        if (embed->kind != FREYA_EMBED_MAP ||
            type->type_args.count != 2) break;
        key_type =
            *(FreyaIrType *const *)freya_vec_get(&type->type_args, 0);
        value_type =
            *(FreyaIrType *const *)freya_vec_get(&type->type_args, 1);
        map = freya_vm_map_new();
        for (i = 0; i < embed->count; i++) {
            FreyaValue key;
            FreyaValue value;
            if (!embed_to_value(vm, &embed->keys[i], key_type,
                                depth + 1, &key)) {
                freya_value_release(map);
                return 0;
            }
            if (!embed_to_value(vm, &embed->items[i], value_type,
                                depth + 1, &value)) {
                freya_value_release(key);
                freya_value_release(map);
                return 0;
            }
            freya_vm_map_insert_owned(&map, key, value);
        }
        *out = map;
        return 1;
    }
    case FREYA_TYPE_STRUCT: {
        const FreyaIrStructDecl *decl =
            find_struct_decl(vm->compiled, type);
        FreyaValue value;
        if (embed->kind != FREYA_EMBED_STRUCT || decl == NULL ||
            embed->count != decl->fields.count) break;
        value = freya_value_struct(decl);
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, i);
            size_t at = i;
            if (embed->field_names != NULL) {
                size_t j;
                at = embed->count;
                for (j = 0; j < embed->count; j++) {
                    if (embed->field_names[j] != NULL &&
                        strcmp(embed->field_names[j],
                               field->name) == 0) {
                        at = j;
                        break;
                    }
                }
                if (at == embed->count) {
                    freya_value_release(value);
                    set_error(vm, "embed struct is missing a field");
                    return 0;
                }
            }
            if (!embed_to_value(vm, &embed->items[at], field->type,
                                depth + 1,
                                &value.struct_fields[i])) {
                freya_value_release(value);
                return 0;
            }
        }
        *out = value;
        return 1;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaIrEnumDecl *decl =
            find_enum_decl(vm->compiled, type);
        size_t variant;
        if (embed->kind != FREYA_EMBED_ENUM || decl == NULL ||
            embed->string_value == NULL) {
            break;
        }
        for (variant = 0; variant < decl->variants.count;
             variant++) {
            const FreyaIrEnumVariant *entry =
                (const FreyaIrEnumVariant *)freya_vec_get(
                    &decl->variants, variant);
            FreyaValue payload;
            if (strcmp(entry->name, embed->string_value) != 0) {
                continue;
            }
            if (entry->payload == NULL ||
                entry->payload->kind == FREYA_TYPE_VOID) {
                if (embed->count != 0) break;
                *out = freya_value_enum(decl, variant,
                                        freya_value_void());
                return 1;
            }
            if (embed->count != 1 || embed->items == NULL) {
                break;
            }
            if (!embed_to_value(vm, &embed->items[0],
                                entry->payload, depth + 1,
                                &payload)) {
                return 0;
            }
            *out = freya_value_enum(decl, variant, payload);
            return 1;
        }
        break;
    }
    case FREYA_TYPE_SET: {
        FreyaValue set;
        const FreyaIrType *elem_type;
        if (embed->kind != FREYA_EMBED_SET ||
            type->type_args.count != 1) {
            break;
        }
        elem_type = *(FreyaIrType *const *)freya_vec_get(
            &type->type_args, 0);
        set = freya_vm_set_new();
        for (i = 0; i < embed->count; i++) {
            FreyaValue element;
            if (!embed_to_value(vm, &embed->items[i], elem_type,
                                depth + 1, &element)) {
                freya_value_release(set);
                return 0;
            }
            freya_vm_set_insert_owned(&set, element);
        }
        *out = set;
        return 1;
    }
    case FREYA_TYPE_RANGE:
        if (embed->kind != FREYA_EMBED_RANGE ||
            embed->count != 1 || embed->items == NULL ||
            embed->items[0].kind != FREYA_EMBED_INT) {
            break;
        }
        *out = freya_value_range(embed->int_value,
                                 embed->items[0].int_value,
                                 embed->bool_value != 0);
        return 1;
    case FREYA_TYPE_PTR:
        if (embed->kind != FREYA_EMBED_PTR) break;
        *out = freya_value_ptr(
            (void *)(uintptr_t)embed->int_value);
        return 1;
    default:
        break;
    }
    set_error(vm, "embed value kind does not match the "
                  "declared type");
    return 0;
}

static int value_to_embed(FreyaEmbedVm *vm, FreyaValue value,
                          int depth, FreyaEmbedValue *out) {
    size_t i;
    *out = freya_embed_void();
    if (depth > 64) {
        set_error(vm, "result value is nested too deeply");
        return 0;
    }
    switch (value.kind) {
    case FREYA_TYPE_VOID:
        return 1;
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_CHAR:
        *out = freya_embed_int(value.int_value);
        return 1;
    case FREYA_TYPE_U64:
        *out = freya_embed_int((int64_t)value.uint_value);
        return 1;
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
        *out = freya_embed_float(value.float_value);
        return 1;
    case FREYA_TYPE_BOOL:
        *out = freya_embed_bool(value.bool_value);
        return 1;
    case FREYA_TYPE_STRING:
        *out = freya_embed_string(value.string->data);
        return 1;
    case FREYA_TYPE_ARRAY: {
        FreyaEmbedValue *items = NULL;
        if (value.array->length > 0) {
            items = (FreyaEmbedValue *)calloc(
                value.array->length, sizeof *items);
            if (items == NULL) exit(1);
        }
        for (i = 0; i < value.array->length; i++) {
            if (!value_to_embed(vm, value.array->items[i],
                                depth + 1, &items[i])) {
                FreyaEmbedValue tree =
                    freya_embed_array(items, value.array->length);
                freya_embed_value_free(&tree);
                return 0;
            }
        }
        *out = freya_embed_array(items, value.array->length);
        return 1;
    }
    case FREYA_TYPE_TUPLE: {
        FreyaEmbedValue *items = NULL;
        if (value.tuple_length > 0) {
            items = (FreyaEmbedValue *)calloc(value.tuple_length,
                                              sizeof *items);
            if (items == NULL) exit(1);
        }
        for (i = 0; i < value.tuple_length; i++) {
            if (!value_to_embed(vm, value.tuple_fields[i],
                                depth + 1, &items[i])) {
                FreyaEmbedValue tree =
                    freya_embed_tuple(items, value.tuple_length);
                freya_embed_value_free(&tree);
                return 0;
            }
        }
        *out = freya_embed_tuple(items, value.tuple_length);
        return 1;
    }
    case FREYA_TYPE_MAP: {
        size_t count = freya_vm_map_count(&value);
        const FreyaValue *entries = freya_vm_map_entries(&value);
        FreyaEmbedValue *keys = NULL;
        FreyaEmbedValue *values = NULL;
        if (count > 0) {
            keys = (FreyaEmbedValue *)calloc(count, sizeof *keys);
            values =
                (FreyaEmbedValue *)calloc(count, sizeof *values);
            if (keys == NULL || values == NULL) exit(1);
        }
        for (i = 0; i < count; i++) {
            if (!value_to_embed(vm, entries[i * 2], depth + 1,
                                &keys[i]) ||
                !value_to_embed(vm, entries[i * 2 + 1], depth + 1,
                                &values[i])) {
                FreyaEmbedValue tree =
                    freya_embed_map(keys, values, count);
                freya_embed_value_free(&tree);
                return 0;
            }
        }
        *out = freya_embed_map(keys, values, count);
        return 1;
    }
    case FREYA_TYPE_STRUCT: {
        const FreyaIrStructDecl *decl = value.struct_decl;
        FreyaEmbedValue *fields = NULL;
        const char **names = NULL;
        if (decl->fields.count > 0) {
            fields = (FreyaEmbedValue *)calloc(decl->fields.count,
                                               sizeof *fields);
            names = (const char **)calloc(decl->fields.count,
                                          sizeof *names);
            if (fields == NULL || names == NULL) exit(1);
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *field =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, i);
            names[i] = field->name;
            if (!value_to_embed(vm, value.struct_fields[i],
                                depth + 1, &fields[i])) {
                FreyaEmbedValue tree = freya_embed_struct(
                    decl->name, names, fields, decl->fields.count);
                free((void *)names);
                freya_embed_value_free(&tree);
                return 0;
            }
        }
        *out = freya_embed_struct(decl->name, names, fields,
                                  decl->fields.count);
        free((void *)names);
        return 1;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaIrEnumDecl *decl = value.enum_decl;
        const FreyaIrEnumVariant *variant =
            (const FreyaIrEnumVariant *)freya_vec_get(
                &decl->variants, value.enum_variant);
        FreyaEmbedValue payload = freya_embed_void();
        if (variant->payload != NULL &&
            variant->payload->kind != FREYA_TYPE_VOID) {
            if (!value_to_embed(vm, *value.enum_payload,
                                depth + 1, &payload)) {
                return 0;
            }
            *out = freya_embed_enum(decl->name, variant->name,
                                    &payload);
        } else {
            *out = freya_embed_enum(decl->name, variant->name,
                                    NULL);
        }
        return 1;
    }
    case FREYA_TYPE_SET: {
        size_t count = freya_vm_map_count(&value);
        const FreyaValue *entries = freya_vm_map_entries(&value);
        FreyaEmbedValue *items = NULL;
        if (count > 0) {
            items = (FreyaEmbedValue *)calloc(count,
                                              sizeof *items);
            if (items == NULL) exit(1);
        }
        for (i = 0; i < count; i++) {
            if (!value_to_embed(vm, entries[i], depth + 1,
                                &items[i])) {
                FreyaEmbedValue tree =
                    freya_embed_set(items, count);
                freya_embed_value_free(&tree);
                return 0;
            }
        }
        *out = freya_embed_set(items, count);
        return 1;
    }
    case FREYA_TYPE_RANGE:
        *out = freya_embed_range(value.range_start,
                                 value.range_end,
                                 value.range_inclusive);
        return 1;
    case FREYA_TYPE_PTR:
        *out = freya_embed_ptr(freya_value_as_ptr(value));
        return 1;
    default:
        set_error(vm, "result kind has no embed value tree "
                      "form");
        return 0;
    }
}

FreyaEmbedStatus freya_embed_register_native_typed(
    FreyaEmbedVm *vm, const char *name, const char *signature,
    FreyaEmbedNative callback, void *userdata) {
    FreyaEmbedStatus status;
    if (signature == NULL) {
        return FREYA_EMBED_ERROR;
    }
    status = freya_embed_register_native(vm, name, NULL, 0,
                                         FREYA_EMBED_VOID, callback,
                                         userdata);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    vm->natives[vm->native_count - 1].signature =
        duplicate_text(signature);
    return FREYA_EMBED_OK;
}

static FreyaTypeKind embed_kind_to_type(FreyaEmbedKind kind) {
    switch (kind) {
    case FREYA_EMBED_INT:
        return FREYA_TYPE_INT;
    case FREYA_EMBED_FLOAT:
        return FREYA_TYPE_FLOAT;
    case FREYA_EMBED_BOOL:
        return FREYA_TYPE_BOOL;
    case FREYA_EMBED_STRING:
        return FREYA_TYPE_STRING;
    default:
        return FREYA_TYPE_VOID;
    }
}

static FreyaType *make_type(FreyaArena *arena, FreyaEmbedKind kind) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(arena, sizeof *type);
    memset(type, 0, sizeof *type);
    type->kind = embed_kind_to_type(kind);
    type->span = freya_span_make(0, 0, 1, 1);
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}

/* A declared type and a registered type name the same type
   when their shapes match and named types match exactly or by
   the unqualified suffix: a declaration in an imported module
   carries the loader-qualified name (lib.Point), while a
   registration signature is written with the bare name
   (Point). Type aliases expand on both sides. */
static int host_name_matches(const char *declared,
                             const char *registered) {
    size_t declared_length;
    size_t registered_length;
    const char *suffix;
    if (declared == NULL || registered == NULL) return 0;
    if (strcmp(declared, registered) == 0) return 1;
    declared_length = strlen(declared);
    registered_length = strlen(registered);
    if (declared_length > registered_length) {
        suffix = declared + declared_length - registered_length;
        return suffix[-1] == '.' &&
               strcmp(suffix, registered) == 0;
    }
    if (registered_length > declared_length) {
        suffix =
            registered + registered_length - declared_length;
        return suffix[-1] == '.' &&
               strcmp(suffix, declared) == 0;
    }
    return 0;
}

static const FreyaType *resolve_host_alias(
    const FreyaProgram *program, const FreyaType *type) {
    int depth;
    for (depth = 0; depth < 16 && type != NULL &&
                    type->kind == FREYA_TYPE_STRUCT &&
                    type->struct_name != NULL &&
                    type->type_args.count == 0;
         depth++) {
        const FreyaType *expanded = NULL;
        size_t i;
        for (i = 0; i < program->aliases.count; i++) {
            const FreyaAliasDecl *alias =
                (const FreyaAliasDecl *)freya_vec_get(
                    &program->aliases, i);
            if (host_name_matches(alias->name,
                                  type->struct_name)) {
                expanded = alias->type;
                break;
            }
        }
        if (expanded == NULL) break;
        type = expanded;
    }
    return type;
}

static int host_type_equal(const FreyaProgram *program,
                           const FreyaType *declared,
                           const FreyaType *registered) {
    size_t i;
    declared = resolve_host_alias(program, declared);
    registered = resolve_host_alias(program, registered);
    if (declared == NULL || registered == NULL ||
        declared->kind != registered->kind) {
        return 0;
    }
    if (declared->elem != NULL || registered->elem != NULL) {
        if (!host_type_equal(program, declared->elem,
                             registered->elem)) {
            return 0;
        }
    }
    if (declared->return_type != NULL ||
        registered->return_type != NULL) {
        if (!host_type_equal(program, declared->return_type,
                             registered->return_type)) {
            return 0;
        }
    }
    if (declared->params.count != registered->params.count ||
        declared->type_args.count !=
            registered->type_args.count) {
        return 0;
    }
    for (i = 0; i < declared->params.count; i++) {
        if (!host_type_equal(
                program,
                *(FreyaType *const *)freya_vec_get(
                    &declared->params, i),
                *(FreyaType *const *)freya_vec_get(
                    &registered->params, i))) {
            return 0;
        }
    }
    for (i = 0; i < declared->type_args.count; i++) {
        if (!host_type_equal(
                program,
                *(FreyaType *const *)freya_vec_get(
                    &declared->type_args, i),
                *(FreyaType *const *)freya_vec_get(
                    &registered->type_args, i))) {
            return 0;
        }
    }
    if (declared->kind == FREYA_TYPE_STRUCT ||
        declared->kind == FREYA_TYPE_ENUM ||
        declared->kind == FREYA_TYPE_DYN ||
        declared->kind == FREYA_TYPE_PARAM) {
        return host_name_matches(declared->struct_name,
                                 registered->struct_name);
    }
    return 1;
}

/* The registration signature as a function type: the parsed
   typed signature, or the scalar kinds. NULL when a typed
   signature does not parse as a function type. */
static FreyaType *registration_fn_type(
    FreyaArena *arena, NativeRegistration *registration) {
    FreyaType *fn_type;
    size_t k;
    if (registration->signature != NULL) {
        FreyaDiagList diags;
        FreyaLexResult lexed;
        freya_diag_init(&diags);
        lexed = freya_lex(arena, registration->signature,
                          strlen(registration->signature),
                          &diags);
        fn_type = freya_parse_type_tokens(
            arena, (const FreyaToken *)lexed.tokens.items,
            lexed.tokens.count - 1, &diags);
        if (fn_type == NULL ||
            fn_type->kind != FREYA_TYPE_FUNCTION) {
            return NULL;
        }
        return fn_type;
    }
    fn_type =
        (FreyaType *)freya_arena_alloc(arena, sizeof *fn_type);
    memset(fn_type, 0, sizeof *fn_type);
    fn_type->kind = FREYA_TYPE_FUNCTION;
    fn_type->span = freya_span_make(0, 0, 1, 1);
    freya_vec_init(&fn_type->type_args, sizeof(FreyaType *));
    freya_vec_init(&fn_type->params, sizeof(FreyaType *));
    fn_type->return_type =
        make_type(arena, registration->return_kind);
    for (k = 0; k < registration->param_count; k++) {
        FreyaType *param_type =
            make_type(arena, registration->param_kinds[k]);
        FREYA_VEC_PUSH(arena, &fn_type->params, FreyaType *,
                       param_type);
    }
    return fn_type;
}

/* Reconciles registrations with the loaded program. A source
   host declaration of the registered name is satisfied by the
   registration when the signatures match, and keeps its
   declared signature for checking; a mismatch is an error
   here, never a duplicate declaration. A registration with no
   declaration appends a synthesized is_host declaration, as
   before. A declaration with no registration keeps no index
   until the checker assigns one past every registration, so
   calling it reports "host function is not registered".
   Returns 0 with the error set on a signature mismatch. */
static int synthesize_host_decls(FreyaEmbedVm *vm,
                                 FreyaArena *arena,
                                 FreyaProgram *program) {
    size_t i;
    size_t j;
    for (i = 0; i < vm->native_count; i++) {
        NativeRegistration *registration = &vm->natives[i];
        FreyaFunction *declared = NULL;
        FreyaType *fn_type;
        registration->owner = vm;
        for (j = 0; j < program->functions.count; j++) {
            FreyaFunction *function =
                (FreyaFunction *)freya_vec_get(
                    &program->functions, j);
            if (function->is_host &&
                function->host_name != NULL &&
                strcmp(function->host_name,
                       registration->name) == 0) {
                declared = function;
                break;
            }
        }
        fn_type = registration_fn_type(arena, registration);
        if (declared != NULL) {
            int matches = fn_type != NULL &&
                declared->params.count == fn_type->params.count &&
                host_type_equal(program, declared->return_type,
                                fn_type->return_type);
            for (j = 0; matches && j < declared->params.count;
                 j++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &declared->params, j);
                matches = host_type_equal(
                    program, param->type,
                    *(FreyaType *const *)freya_vec_get(
                        &fn_type->params, j));
            }
            if (!matches) {
                snprintf(vm->error, sizeof vm->error,
                         "host function '%s' declaration does "
                         "not match the registered native "
                         "signature",
                         registration->name);
                return 0;
            }
            declared->host_index = i;
            registration->fn_type = fn_type;
            registration->param_count = fn_type->params.count;
            continue;
        }
        {
            FreyaFunction function;
            memset(&function, 0, sizeof function);
            function.name = registration->name;
            function.span = freya_span_make(0, 0, 1, 1);
            function.is_pub = 1;
            function.is_host = 1;
            function.host_name = registration->name;
            function.host_index = i;
            function.has_body = 0;
            function.return_type =
                make_type(arena, registration->return_kind);
            freya_vec_init(&function.type_params,
                           sizeof(FreyaTypeParam));
            freya_vec_init(&function.params,
                           sizeof(FreyaParam));
            freya_vec_init(&function.captures,
                           sizeof(FreyaCapture));
            freya_vec_init(&function.body,
                           sizeof(FreyaStmt *));
            if (fn_type != NULL) {
                registration->fn_type = fn_type;
                function.return_type = fn_type->return_type;
                registration->param_count =
                    fn_type->params.count;
                for (j = 0; j < fn_type->params.count; j++) {
                    FreyaParam param;
                    char name_buffer[32];
                    memset(&param, 0, sizeof param);
                    snprintf(name_buffer, sizeof name_buffer,
                             "arg%zu", j);
                    param.name =
                        freya_arena_strdup(arena, name_buffer);
                    param.span = function.span;
                    param.type = *(FreyaType **)freya_vec_get(
                        &fn_type->params, j);
                    FREYA_VEC_PUSH(arena, &function.params,
                                   FreyaParam, param);
                }
            } else {
                for (j = 0; j < registration->param_count;
                     j++) {
                    FreyaParam param;
                    char name_buffer[32];
                    memset(&param, 0, sizeof param);
                    snprintf(name_buffer, sizeof name_buffer,
                             "arg%zu", j);
                    param.name =
                        freya_arena_strdup(arena, name_buffer);
                    param.span = function.span;
                    param.type = make_type(
                        arena, registration->param_kinds[j]);
                    FREYA_VEC_PUSH(arena, &function.params,
                                   FreyaParam, param);
                }
            }
            FREYA_VEC_PUSH(arena, &program->functions,
                           FreyaFunction, function);
        }
    }
    return 1;
}

/* Host callback trampoline: converts borrowed FreyaValues to
   embed values and the result back. The registration travels
   as userdata. */
static int host_trampoline(void *userdata, const FreyaValue *args,
                           size_t argc, FreyaValue *result,
                           char *error, size_t error_capacity) {
    NativeRegistration *registration =
        (NativeRegistration *)userdata;
    FreyaEmbedValue embed_args_buffer[16] = {{0}};
    FreyaEmbedValue *embed_args = embed_args_buffer;
    FreyaEmbedValue embed_result = freya_embed_void();
    size_t i;
    int status;
    if (argc > 16) {
        embed_args = (FreyaEmbedValue *)calloc(argc,
                                               sizeof *embed_args);
        if (embed_args == NULL) {
            snprintf(error, error_capacity, "out of memory");
            return 1;
        }
    }
    for (i = 0; i < argc; i++) {
        if (!value_to_embed(registration->owner, args[i], 0,
                            &embed_args[i])) {
            size_t j;
            for (j = 0; j < i; j++) {
                freya_embed_value_free(&embed_args[j]);
            }
            if (embed_args != embed_args_buffer) {
                free(embed_args);
            }
            snprintf(error, error_capacity, "%s",
                     registration->owner->error);
            return 1;
        }
    }
    status = registration->callback(registration->userdata,
                                    embed_args, argc,
                                    &embed_result, error,
                                    error_capacity);
    for (i = 0; i < argc; i++) {
        freya_embed_value_free(&embed_args[i]);
    }
    if (embed_args != embed_args_buffer) {
        free(embed_args);
    }
    if (status != 0) {
        freya_embed_value_free(&embed_result);
        return status;
    }
    if (registration->ir_return_type == NULL ||
        !embed_to_value(registration->owner, &embed_result,
                        registration->ir_return_type, 0,
                        result)) {
        snprintf(error, error_capacity, "%s",
                 registration->owner->error);
        freya_embed_value_free(&embed_result);
        return 1;
    }
    freya_embed_value_free(&embed_result);
    return 0;
}

static FreyaVmOptions embed_vm_options(FreyaEmbedVm *vm,
                                       FreyaHostFunction *host_table) {
    FreyaVmOptions options;
    size_t i;
    memset(&options, 0, sizeof options);
    options.jit_enabled = vm->config.jit_enabled;
    options.jit_threshold = 32;
    options.jit = vm->config.jit_enabled ? freya_jit_interface()
                                         : NULL;
    options.instruction_budget = vm->config.instruction_budget;
    options.memory_cap = vm->config.memory_cap;
    /* The VM treats a zero mask as all capabilities; the
       embedding mask is explicit, so a sentinel bit keeps an
       empty mask empty. */
    options.capabilities = vm->config.capabilities | (1u << 31);
    for (i = 0; i < vm->native_count; i++) {
        host_table[i].name = vm->natives[i].name;
        host_table[i].callback = host_trampoline;
        host_table[i].userdata = &vm->natives[i];
    }
    options.host_functions = host_table;
    options.host_function_count = vm->native_count;
    return options;
}

/* Runs one compiled function under the sandbox. A memory-cap
   breach is recovered inside freya_vm_call_function, which
   unwinds and finishes the VM; here it poisons the embed VM
   and reports as an error value. */
static FreyaEmbedStatus run_function(FreyaEmbedVm *vm,
                                     size_t function_index,
                                     FreyaValue *args, size_t argc,
                                     FreyaValue *result_out,
                                     int *exit_code_out) {
    FreyaHostFunction *host_table = NULL;
    FreyaVmOptions options;
    FreyaDiagList diags;
    FreyaValue result = freya_value_void();
    int status;
    if (vm->native_count > 0) {
        host_table = (FreyaHostFunction *)malloc(
            vm->native_count * sizeof *host_table);
        if (host_table == NULL) {
            exit(1);
        }
    }
    options = embed_vm_options(vm, host_table);
    {
        jmp_buf cap_jump;
        int cap_exceeded = 0;
        options.memory_cap_jump = &cap_jump;
        options.memory_cap_exceeded = &cap_exceeded;
        freya_diag_init(&diags);
        status = freya_vm_call_function(
            vm->arena, vm->compiled, &diags,
            vm->config.output == NULL ? stdout : vm->config.output,
            options, function_index, args, argc, &result);
        free(host_table);
        if (cap_exceeded) {
            return set_error(vm, "memory cap exceeded");
        }
    }
    if (status == 0) {
        *result_out = result;
        return FREYA_EMBED_OK;
    }
    freya_value_release(result);
    if (diags.items.count == 0) {
        /* No diagnostic means exit carried the status. */
        if (exit_code_out != NULL) {
            *exit_code_out = status;
        }
        return FREYA_EMBED_EXITED;
    }
    return set_diag_error(vm, &diags, "runtime error");
}

static FreyaEmbedStatus load_common(FreyaEmbedVm *vm,
                                    const char *name,
                                    const char *source,
                                    int require_main,
                                    FreyaCompiledProgram **compiled_out,
                                    FreyaArena **arena_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCheckOptions check_options;
    FreyaCompileOptions compile_options;
    FreyaCompiledProgram *compiled;
    int status;
    freya_diag_init(&diags);
    status = freya_load_program_source(arena, name, source,
                                       strlen(source), &program,
                                       &diags);
    if (status != 0) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "could not load program");
        freya_arena_free(arena);
        return result;
    }
    if (!synthesize_host_decls(vm, arena, &program)) {
        freya_arena_free(arena);
        return FREYA_EMBED_ERROR;
    }
    memset(&check_options, 0, sizeof check_options);
    check_options.require_main = require_main;
    if (!freya_check_with_options(arena, &program, &diags,
                                  check_options)) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "type check failed");
        freya_arena_free(arena);
        return result;
    }
    memset(&compile_options, 0, sizeof compile_options);
    compiled = freya_compile_with_options(arena, &program, &diags,
                                          compile_options);
    if (compiled == NULL) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "compilation failed");
        freya_arena_free(arena);
        return result;
    }
    {
        size_t i;
        size_t j;
        for (i = 0; i < vm->native_count; i++) {
            vm->natives[i].ir_return_type = NULL;
            for (j = 0; j < compiled->function_count; j++) {
                const FreyaIrFunction *decl =
                    compiled->functions[j].decl;
                if (decl != NULL && decl->is_host &&
                    decl->host_index == i) {
                    vm->natives[i].ir_return_type =
                        decl->return_type;
                }
            }
        }
    }
    *compiled_out = compiled;
    *arena_out = arena;
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_generate_cpp_ex(
    FreyaEmbedVm *vm, const char *name, const char *source,
    char **cpp_out, int *uses_support_bundle_out) {
    FreyaArena *arena;
    FreyaProgram program;
    FreyaDiagList diags;
    FreyaCheckOptions check_options;
    FreyaCppOutput generated;
    int status;
    if (vm == NULL || name == NULL || source == NULL ||
        cpp_out == NULL) {
        return FREYA_EMBED_ERROR;
    }
    *cpp_out = NULL;
    if (uses_support_bundle_out != NULL) {
        *uses_support_bundle_out = 0;
    }
    arena = freya_arena_new();
    freya_diag_init(&diags);
    status = freya_load_program_source(arena, name, source,
                                       strlen(source), &program,
                                       &diags);
    if (status != 0) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "could not load program");
        freya_arena_free(arena);
        return result;
    }
    if (!synthesize_host_decls(vm, arena, &program)) {
        freya_arena_free(arena);
        return FREYA_EMBED_ERROR;
    }
    memset(&check_options, 0, sizeof check_options);
    check_options.require_main = 1;
    if (!freya_check_with_options(arena, &program, &diags,
                                  check_options)) {
        FreyaEmbedStatus result =
            set_diag_error(vm, &diags, "type check failed");
        freya_arena_free(arena);
        return result;
    }
    if (!freya_generate_cpp_output(arena, &program, name,
                                   &diags, &generated)) {
        FreyaEmbedStatus result = set_diag_error(
            vm, &diags, "C++ code generation failed");
        freya_arena_free(arena);
        return result;
    }
    freya_arena_free(arena);
    *cpp_out = generated.source;
    if (uses_support_bundle_out != NULL) {
        *uses_support_bundle_out =
            generated.uses_support_bundle;
    }
    vm->error[0] = '\0';
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_generate_cpp(FreyaEmbedVm *vm,
                                          const char *name,
                                          const char *source,
                                          char **cpp_out) {
    return freya_embed_generate_cpp_ex(vm, name, source,
                                       cpp_out, NULL);
}

const char *freya_embed_cpp_support_bundle_filename(void) {
    return freya_cpp_support_bundle_filename();
}

size_t freya_embed_cpp_support_bundle_length(void) {
    return freya_cpp_support_bundle_length();
}

FreyaEmbedStatus freya_embed_cpp_support_bundle_copy(
    unsigned char *destination, size_t capacity) {
    return freya_cpp_support_bundle_copy(destination, capacity)
               ? FREYA_EMBED_OK
               : FREYA_EMBED_ERROR;
}

FreyaEmbedStatus freya_embed_load_source(FreyaEmbedVm *vm,
                                         const char *name,
                                         const char *source) {
    FreyaCompiledProgram *compiled = NULL;
    FreyaArena *arena = NULL;
    FreyaEmbedStatus status;
    if (vm == NULL || name == NULL || source == NULL) {
        return FREYA_EMBED_ERROR;
    }
    status = load_common(vm, name, source, 0, &compiled, &arena);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    if (vm->compiled != NULL) {
        freya_compiled_program_free(vm->compiled);
    }
    if (vm->arena != NULL) {
        freya_arena_free(vm->arena);
    }
    vm->compiled = compiled;
    vm->arena = arena;
    free(vm->source_name);
    free(vm->source_text);
    vm->source_name = duplicate_text(name);
    vm->source_text = duplicate_text(source);
    vm->error[0] = '\0';
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_load_file(FreyaEmbedVm *vm,
                                       const char *path) {
    FILE *file;
    char *source;
    size_t length = 0;
    size_t capacity = 8192;
    FreyaEmbedStatus status;
    if (vm == NULL || path == NULL) {
        return FREYA_EMBED_ERROR;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        return set_error(vm, "could not open file");
    }
    source = (char *)malloc(capacity);
    if (source == NULL) {
        fclose(file);
        exit(1);
    }
    for (;;) {
        size_t got;
        if (length + 1 >= capacity) {
            capacity *= 2;
            source = (char *)realloc(source, capacity);
            if (source == NULL) {
                fclose(file);
                exit(1);
            }
        }
        got = fread(source + length, 1, capacity - length - 1, file);
        length += got;
        if (got == 0) {
            break;
        }
    }
    fclose(file);
    source[length] = '\0';
    status = freya_embed_load_source(vm, path, source);
    free(source);
    return status;
}

static int find_function(FreyaEmbedVm *vm, const char *name,
                         size_t *index_out) {
    size_t i;
    for (i = 0; i < vm->compiled->function_count; i++) {
        const FreyaCompiledFunction *function =
            &vm->compiled->functions[i];
        if (function->name != NULL &&
            strcmp(function->name, name) == 0 &&
            function->capture_count == 0) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static FreyaEmbedStatus convert_result(FreyaEmbedVm *vm,
                                       FreyaValue value,
                                       FreyaEmbedValue *result_out) {
    FreyaEmbedValue result;
    int ok = value_to_embed(vm, value, 0, &result);
    freya_value_release(value);
    if (!ok) {
        return FREYA_EMBED_ERROR;
    }
    if (result_out != NULL) {
        *result_out = result;
    } else {
        freya_embed_value_free(&result);
    }
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_call(FreyaEmbedVm *vm, const char *name,
                                  const FreyaEmbedValue *args,
                                  size_t argc,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out) {
    size_t index;
    const FreyaCompiledFunction *function;
    FreyaValue values[16];
    FreyaValue result;
    FreyaEmbedStatus status;
    size_t i;
    if (vm == NULL || name == NULL || vm->compiled == NULL) {
        if (vm != NULL) {
            set_error(vm, "no program loaded");
        }
        return FREYA_EMBED_ERROR;
    }
    if (!find_function(vm, name, &index)) {
        char message[256];
        snprintf(message, sizeof message, "no function '%s'", name);
        return set_error(vm, message);
    }
    function = &vm->compiled->functions[index];
    if (function->is_async || function->is_generator ||
        function->is_extern || function->is_host) {
        return set_error(vm, "function is async, a generator, "
                             "extern, or native; call a plain "
                             "Freya function (block_on inside "
                             "Freya for async)");
    }
    if (argc != function->arity || argc > 16) {
        return set_error(vm, "argument count does not match the "
                             "function");
    }
    for (i = 0; i < argc; i++) {
        const FreyaIrParam *param =
            (const FreyaIrParam *)freya_vec_get(
                &function->decl->params, i);
        if (!embed_to_value(vm, &args[i], param->type, 0,
                            &values[i])) {
            size_t j;
            for (j = 0; j < i; j++) {
                freya_value_release(values[j]);
            }
            return FREYA_EMBED_ERROR;
        }
    }
    status = run_function(vm, index, values, argc, &result,
                          exit_code_out);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    return convert_result(vm, result, result_out);
}

FreyaEmbedStatus freya_embed_run_main(FreyaEmbedVm *vm,
                                      int *exit_code_out) {
    FreyaValue result;
    FreyaEmbedStatus status;
    if (vm == NULL || vm->compiled == NULL) {
        if (vm != NULL) {
            set_error(vm, "no program loaded");
        }
        return FREYA_EMBED_ERROR;
    }
    if (vm->compiled->main_index < 0) {
        return set_error(vm, "program has no main function");
    }
    status = run_function(vm, (size_t)vm->compiled->main_index,
                          NULL, 0, &result, exit_code_out);
    if (status != FREYA_EMBED_OK) {
        return status;
    }
    if (result.kind == FREYA_TYPE_INT && exit_code_out != NULL) {
        *exit_code_out = (int)result.int_value;
    }
    freya_value_release(result);
    return FREYA_EMBED_OK;
}

FreyaEmbedStatus freya_embed_eval(FreyaEmbedVm *vm,
                                  const char *expression,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out) {
    static const char *const type_names[5] = {"int", "float",
                                              "bool", "string",
                                              "void"};
    size_t attempt;
    if (vm == NULL || expression == NULL) {
        return FREYA_EMBED_ERROR;
    }
    for (attempt = 0; attempt < 5; attempt++) {
        size_t capacity = (vm->source_text == NULL
                               ? 0
                               : strlen(vm->source_text)) +
                          strlen(expression) + 256;
        char *source = (char *)malloc(capacity);
        FreyaCompiledProgram *compiled = NULL;
        FreyaArena *arena = NULL;
        FreyaEmbedStatus status;
        if (source == NULL) {
            exit(1);
        }
        snprintf(source, capacity,
                 "%s\nprivate function __freya_embed_eval() -> %s:\n"
                 "\treturn %s\nend\n",
                 vm->source_text == NULL ? "" : vm->source_text,
                 type_names[attempt], expression);
        if (attempt == 4) {
            /* void: the expression is a statement. */
            snprintf(source, capacity,
                     "%s\nprivate function __freya_embed_eval() -> void:\n"
                     "\t%s\nend\n",
                     vm->source_text == NULL ? ""
                                             : vm->source_text,
                     expression);
        }
        status = load_common(
            vm,
            vm->source_name == NULL ? "<eval>" : vm->source_name,
            source, 0, &compiled, &arena);
        free(source);
        if (status != FREYA_EMBED_OK) {
            continue;
        }
        {
            FreyaCompiledProgram *saved_compiled = vm->compiled;
            FreyaArena *saved_arena = vm->arena;
            size_t index;
            FreyaValue result;
            vm->compiled = compiled;
            vm->arena = arena;
            if (!find_function(vm, "__freya_embed_eval", &index)) {
                vm->compiled = saved_compiled;
                vm->arena = saved_arena;
                freya_compiled_program_free(compiled);
                freya_arena_free(arena);
                return set_error(vm, "eval wrapper missing");
            }
            status = run_function(vm, index, NULL, 0, &result,
                                  exit_code_out);
            vm->compiled = saved_compiled;
            vm->arena = saved_arena;
            freya_compiled_program_free(compiled);
            freya_arena_free(arena);
            if (status != FREYA_EMBED_OK) {
                return status;
            }
            return convert_result(vm, result, result_out);
        }
    }
    return set_error(vm, "expression does not check as int, "
                         "float, bool, string, or void");
}
