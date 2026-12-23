#include "codegen/internal.h"

/* Declaration lookup, helper demand, Freya-to-C++ type mapping, and
   dyn vtable flattening. */

int cpp_find_function(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < gen->program->functions.count; i++) {
        FreyaIrFunction *function = (FreyaIrFunction *)freya_vec_get(
            &gen->program->functions, i);
        if (strcmp(function->name, name) == 0) return (int)i;
    }
    return -1;
}

int cpp_find_struct(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < gen->program->structs.count; i++) {
        FreyaIrStructDecl *decl = (FreyaIrStructDecl *)freya_vec_get(
            &gen->program->structs, i);
        if (strcmp(decl->name, name) == 0) return (int)i;
    }
    return -1;
}

int cpp_find_enum(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return -1;
    for (i = 0; i < gen->program->enums.count; i++) {
        FreyaIrEnumDecl *decl = (FreyaIrEnumDecl *)freya_vec_get(
            &gen->program->enums, i);
        if (strcmp(decl->name, name) == 0) return (int)i;
    }
    return -1;
}

/* A substituted generic type may carry the bare declaration
   name with concrete type arguments (Option with [int]) where
   the monomorphized declaration is named Option<int>. */
int cpp_find_struct_type(Codegen *gen, FreyaIrType *type) {
    int index = cpp_find_struct(gen, type->struct_name);
    char mangled[512];
    if (index >= 0 || type->type_args.count == 0) return index;
    freya_ir_type_mangled_name(type, mangled, sizeof mangled);
    return cpp_find_struct(gen, mangled);
}

int cpp_find_enum_type(Codegen *gen, FreyaIrType *type) {
    int index = cpp_find_enum(gen, type->struct_name);
    char mangled[512];
    if (index >= 0 || type->type_args.count == 0) return index;
    freya_ir_type_mangled_name(type, mangled, sizeof mangled);
    return cpp_find_enum(gen, mangled);
}


const FreyaIrConstDecl *cpp_find_constant(Codegen *gen,
                                        const char *name) {
    size_t i;
    if (name == NULL) return NULL;
    for (i = 0; i < gen->program->constants.count; i++) {
        const FreyaIrConstDecl *decl =
            (const FreyaIrConstDecl *)freya_vec_get(
                &gen->program->constants, i);
        if (strcmp(decl->name, name) == 0) return decl;
    }
    return NULL;
}

FreyaIrFunction *cpp_function_at(Codegen *gen, int index) {
    return (FreyaIrFunction *)freya_vec_get(&gen->program->functions,
                                          (size_t)index);
}

FreyaIrStructDecl *cpp_struct_at(Codegen *gen, int index) {
    return (FreyaIrStructDecl *)freya_vec_get(&gen->program->structs,
                                            (size_t)index);
}

FreyaIrEnumDecl *cpp_enum_at(Codegen *gen, int index) {
    return (FreyaIrEnumDecl *)freya_vec_get(&gen->program->enums,
                                          (size_t)index);
}

void cpp_type_list_add(Codegen *gen, CppTypeList *list,
                       FreyaIrType *type) {
    size_t i;
    if (type == NULL) return;
    for (i = 0; i < list->count; i++) {
        if (freya_ir_type_equal(list->items[i], type)) return;
    }
    if (list->count == list->capacity) {
        list->capacity = list->capacity == 0 ? 16 : list->capacity * 2;
        list->items = (FreyaIrType **)realloc(
            list->items, list->capacity * sizeof *list->items);
        if (list->items == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
    }
    list->items[list->count++] = type;
    (void)gen;
}

int cpp_type_list_index(CppTypeList *list, FreyaIrType *type) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (freya_ir_type_equal(list->items[i], type)) return (int)i;
    }
    return -1;
}

int cpp_dyn_index(Codegen *gen, FreyaIrType *type) {
    size_t i;
    for (i = 0; i < gen->dyn_count; i++) {
        if (freya_ir_type_equal(gen->dyn_types[i], type)) return (int)i;
    }
    if (gen->dyn_count == gen->dyn_capacity) {
        gen->dyn_capacity =
            gen->dyn_capacity == 0 ? 8 : gen->dyn_capacity * 2;
        gen->dyn_types = (FreyaIrType **)realloc(
            gen->dyn_types, gen->dyn_capacity * sizeof *gen->dyn_types);
        if (gen->dyn_types == NULL) {
            fputs("freya: error[E1008]: out of memory\n", stderr);
            exit(2);
        }
    }
    gen->dyn_types[gen->dyn_count] = type;
    return (int)gen->dyn_count++;
}

static int type_needs_generated_hash(FreyaIrType *type) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_ENUM:
    case FREYA_TYPE_RANGE:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (type_needs_generated_hash(
                    *(FreyaIrType **)freya_vec_get(&type->params, i))) {
                return 1;
            }
        }
        return type->params.count > 0;
    default:
        return 0;
    }
}

void cpp_demand_hash(Codegen *gen, FreyaIrType *type) {
    size_t i;
    if (!type_needs_generated_hash(type)) return;
    cpp_type_list_add(gen, &gen->hash_types, type);
    cpp_demand_eq(gen, type);
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            cpp_demand_hash(
                gen, *(FreyaIrType **)freya_vec_get(&type->params, i));
        }
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0) {
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload != NULL) {
                    cpp_demand_hash(gen, variant->payload);
                }
            }
        }
    }
}

static void demand_subtypes(Codegen *gen, FreyaIrType *type,
                            void (*demand)(Codegen *, FreyaIrType *));

void cpp_demand_eq(Codegen *gen, FreyaIrType *type) {
    cpp_type_list_add(gen, &gen->eq_types, type);
    demand_subtypes(gen, type, cpp_demand_eq);
}

void cpp_demand_display(Codegen *gen, FreyaIrType *type) {
    cpp_type_list_add(gen, &gen->display_types, type);
    demand_subtypes(gen, type, cpp_demand_display);
}

void cpp_demand_deepcopy(Codegen *gen, FreyaIrType *type) {
    /* Void has no value to copy: it appears as a function
       return type (a spawned void worker) and as an enum
       payload stored as std::monostate. Demanding a helper
       for it generated `void copy_N(const void& ...)`,
       which does not compile. Callers that copy a value
       never hold a void; subtype walks reach it only
       through signatures and payloads. */
    if (type == NULL || type->kind == FREYA_TYPE_VOID) return;
    cpp_type_list_add(gen, &gen->deepcopy_types, type);
    demand_subtypes(gen, type, cpp_demand_deepcopy);
}

void cpp_demand_tojson(Codegen *gen, FreyaIrType *type) {
    cpp_type_list_add(gen, &gen->tojson_types, type);
    demand_subtypes(gen, type, cpp_demand_tojson);
}

void cpp_demand_fromjson(Codegen *gen, FreyaIrType *type) {
    cpp_type_list_add(gen, &gen->fromjson_types, type);
    demand_subtypes(gen, type, cpp_demand_fromjson);
}

void cpp_demand_getfield(Codegen *gen, FreyaIrType *type) {
    cpp_type_list_add(gen, &gen->getfield_types, type);
    cpp_demand_tojson(gen, type);
}

void cpp_demand_calldyn(Codegen *gen, FreyaIrType *type) {
    cpp_type_list_add(gen, &gen->calldyn_types, type);
}

void cpp_demand_callback(Codegen *gen, FreyaIrType *fn_type) {
    cpp_type_list_add(gen, &gen->callback_types, fn_type);
}

/* Registers every nested type a helper for `type` will call.
   Struct and enum fields are walked through their declarations;
   a visited set in the type list itself bounds recursion through
   recursive types because registration happens before descent in
   each demand function... except the descent here re-enters for
   an already-registered type. The depth cap keeps cyclic type
   graphs finite; helpers for types past the cap are demanded
   again when their own definition is emitted. */
static void demand_subtypes(Codegen *gen, FreyaIrType *type,
                            void (*demand)(Codegen *, FreyaIrType *)) {
    static int depth;
    size_t i;
    if (type == NULL || depth > 64) return;
    depth++;
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_CELL:
        if (type->elem != NULL) demand(gen, type->elem);
        break;
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_DYN:
        for (i = 0; i < type->type_args.count; i++) {
            demand(gen,
                   *(FreyaIrType **)freya_vec_get(&type->type_args, i));
        }
        break;
    case FREYA_TYPE_TUPLE:
    case FREYA_TYPE_FUNCTION:
        for (i = 0; i < type->params.count; i++) {
            demand(gen,
                   *(FreyaIrType **)freya_vec_get(&type->params, i));
        }
        if (type->return_type != NULL) {
            demand(gen, type->return_type);
        }
        break;
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0) {
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            for (i = 0; i < decl->fields.count; i++) {
                FreyaIrStructField *field =
                    (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                      i);
                demand(gen, field->type);
            }
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0) {
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            for (i = 0; i < decl->variants.count; i++) {
                FreyaIrEnumVariant *variant =
                    (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                      i);
                if (variant->payload != NULL) {
                    demand(gen, variant->payload);
                }
            }
        }
        break;
    }
    default:
        break;
    }
    depth--;
}

int cpp_type_is_option(FreyaIrType *type) {
    return type != NULL && type->kind == FREYA_TYPE_ENUM &&
           type->struct_name != NULL &&
           (strcmp(type->struct_name, "Option") == 0 ||
            strncmp(type->struct_name, "Option<", 7) == 0);
}

int cpp_type_is_result(FreyaIrType *type) {
    return type != NULL && type->kind == FREYA_TYPE_ENUM &&
           type->struct_name != NULL &&
           (strcmp(type->struct_name, "Result") == 0 ||
            strncmp(type->struct_name, "Result<", 7) == 0);
}


/* Whether a value of this type can hold a shared reference,
   directly or nested. Conservative on recursive declarations:
   a cycle back to a declaration already being walked counts
   as holding, so the slot is emitted and the trace decides. */
static int type_may_hold_shared(Codegen *gen, FreyaIrType *type,
                                const char **seen,
                                size_t seen_count) {
    size_t i;
    if (type == NULL) return 0;
    switch (type->kind) {
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_FUNCTION:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK:
    case FREYA_TYPE_DYN:
    case FREYA_TYPE_CELL:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (type_may_hold_shared(
                    gen,
                    *(FreyaIrType **)freya_vec_get(&type->params,
                                                   i),
                    seen, seen_count)) {
                return 1;
            }
        }
        return 0;
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        FreyaIrStructDecl *decl;
        if (index < 0) return 1;
        decl = cpp_struct_at(gen, index);
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], decl->name) == 0) return 1;
        }
        if (seen_count >= 64) return 1;
        seen[seen_count] = decl->name;
        for (i = 0; i < decl->fields.count; i++) {
            FreyaIrStructField *field =
                (FreyaIrStructField *)freya_vec_get(&decl->fields,
                                                    i);
            if (type_may_hold_shared(gen, field->type, seen,
                                     seen_count + 1)) {
                return 1;
            }
        }
        return 0;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        FreyaIrEnumDecl *decl;
        if (index < 0) return 1;
        decl = cpp_enum_at(gen, index);
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], decl->name) == 0) return 1;
        }
        if (seen_count >= 64) return 1;
        seen[seen_count] = decl->name;
        for (i = 0; i < decl->variants.count; i++) {
            FreyaIrEnumVariant *variant =
                (FreyaIrEnumVariant *)freya_vec_get(&decl->variants,
                                                    i);
            if (variant->payload != NULL &&
                type_may_hold_shared(gen, variant->payload, seen,
                                     seen_count + 1)) {
                return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

void cpp_emit_frame_slot(Codegen *gen, const char *cpp_name,
                         FreyaIrType *type) {
    const char *seen[64];
    char *slot;
    if (gen->current_function == NULL ||
        (!gen->current_function->is_async &&
         !gen->current_function->is_generator)) {
        return;
    }
    if (type != NULL &&
        !type_may_hold_shared(gen, type, seen, 0)) {
        return;
    }
    slot = cpp_temp(gen, "frame_slot");
    cpp_expr_stmtf(gen, "frt::FrameSlot %s{%s}", slot, cpp_name);
}

char *cpp_type(Codegen *gen, FreyaIrType *type) {
    size_t i;
    CppBuf buf;
    char *result;
    if (type == NULL) return freya_arena_strdup(gen->arena, "void");
    switch (type->kind) {
    case FREYA_TYPE_VOID:
        return freya_arena_strdup(gen->arena, "void");
    case FREYA_TYPE_INT:
        return freya_arena_strdup(gen->arena, "std::int64_t");
    case FREYA_TYPE_I32:
        return freya_arena_strdup(gen->arena, "std::int32_t");
    case FREYA_TYPE_U32:
        return freya_arena_strdup(gen->arena, "std::uint32_t");
    case FREYA_TYPE_U64:
        return freya_arena_strdup(gen->arena, "std::uint64_t");
    case FREYA_TYPE_FLOAT:
        return freya_arena_strdup(gen->arena, "double");
    case FREYA_TYPE_F32:
        return freya_arena_strdup(gen->arena, "float");
    case FREYA_TYPE_BOOL:
        return freya_arena_strdup(gen->arena, "bool");
    case FREYA_TYPE_CHAR:
        return freya_arena_strdup(gen->arena, "char32_t");
    case FREYA_TYPE_STRING:
        return freya_arena_strdup(gen->arena, "std::string");
    case FREYA_TYPE_RANGE:
        return freya_arena_strdup(gen->arena, "frt::Range");
    case FREYA_TYPE_PTR:
        return freya_arena_strdup(gen->arena, "void*");
    case FREYA_TYPE_ARRAY:
        return cpp_format(gen, "frt::Array<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_ITERATOR:
        return cpp_format(gen, "frt::Iter<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_FUTURE:
        return cpp_format(gen, "frt::Future<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_TASK:
        return cpp_format(gen, "frt::Task<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_CHANNEL:
        return cpp_format(gen, "frt::Channel<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_JOIN_HANDLE:
        return cpp_format(gen, "frt::JoinHandle<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_CELL:
        return cpp_format(gen, "frt::Shared<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_CALLBACK:
        cpp_type_list_add(gen, &gen->callback_types, type->elem);
        return cpp_format(gen, "frt::Callback<%s>",
                          cpp_type(gen, type->elem));
    case FREYA_TYPE_MAP: {
        FreyaIrType *key =
            *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
        FreyaIrType *value =
            *(FreyaIrType **)freya_vec_get(&type->type_args, 1);
        cpp_demand_hash(gen, key);
        if (type_needs_generated_hash(key)) {
            int index = cpp_type_list_index(&gen->hash_types, key);
            return cpp_format(gen, "frt::Map<%s, %s, hash_%d, eqh_%d>",
                              cpp_type(gen, key),
                              cpp_type(gen, value), index, index);
        }
        return cpp_format(gen, "frt::Map<%s, %s>", cpp_type(gen, key),
                          cpp_type(gen, value));
    }
    case FREYA_TYPE_SET: {
        FreyaIrType *elem =
            *(FreyaIrType **)freya_vec_get(&type->type_args, 0);
        cpp_demand_hash(gen, elem);
        if (type_needs_generated_hash(elem)) {
            int index = cpp_type_list_index(&gen->hash_types, elem);
            return cpp_format(gen, "frt::Set<%s, hash_%d, eqh_%d>",
                              cpp_type(gen, elem), index, index);
        }
        return cpp_format(gen, "frt::Set<%s>", cpp_type(gen, elem));
    }
    case FREYA_TYPE_TUPLE:
        cpp_buf_init(&buf);
        cpp_buf_puts(&buf, "std::tuple<");
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) cpp_buf_puts(&buf, ", ");
            cpp_buf_puts(&buf, cpp_type(gen, *(FreyaIrType **)freya_vec_get(
                                                 &type->params, i)));
        }
        cpp_buf_puts(&buf, ">");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    case FREYA_TYPE_FUNCTION:
        cpp_buf_init(&buf);
        cpp_buf_printf(&buf, "frt::Function<%s(",
                       cpp_type(gen, type->return_type));
        for (i = 0; i < type->params.count; i++) {
            if (i > 0) cpp_buf_puts(&buf, ", ");
            cpp_buf_puts(&buf, cpp_type(gen, *(FreyaIrType **)freya_vec_get(
                                                 &type->params, i)));
        }
        cpp_buf_puts(&buf, ")>");
        result = freya_arena_strndup(gen->arena, buf.data, buf.length);
        cpp_buf_free(&buf);
        return result;
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index < 0) {
            cpp_error(gen, type->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ code generation does not support the "
                      "unresolved struct type '%s'",
                      type->struct_name);
            return freya_arena_strdup(gen->arena, "void");
        }
        return cpp_format(gen, "st_%d", index);
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index < 0) {
            cpp_error(gen, type->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                      "C++ code generation does not support the "
                      "unresolved enum type '%s'",
                      type->struct_name);
            return freya_arena_strdup(gen->arena, "void");
        }
        return cpp_format(gen, "en_%d", index);
    }
    case FREYA_TYPE_DYN:
        return cpp_format(gen, "dyn_%d", cpp_dyn_index(gen, type));
    default: {
        char name[256];
        freya_ir_type_name(type, name, sizeof name);
        cpp_error(gen, type->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support values of "
                  "type '%s' here",
                  name);
        return freya_arena_strdup(gen->arena, "void");
    }
    }
}

/* Const reference to a value type. Pointer types need the
   const after the star: const void*& is a reference to a
   pointer to const, which neither binds a void* argument
   nor returns as void*. */
char *cpp_const_ref_type(Codegen *gen, FreyaIrType *type) {
    if (type != NULL && type->kind == FREYA_TYPE_PTR) {
        return freya_arena_strdup(gen->arena, "void* const&");
    }
    return cpp_format(gen, "const %s&", cpp_type(gen, type));
}

char *cpp_storage_type(Codegen *gen, FreyaIrType *type) {
    if (type != NULL && type->kind == FREYA_TYPE_VOID) {
        return freya_arena_strdup(gen->arena, "frt::Unit");
    }
    return cpp_type(gen, type);
}

/* Enum construction: en_N{tag, variant} with the payload placed
   by index, so duplicate payload types stay unambiguous. */
char *cpp_enum_make(Codegen *gen, FreyaIrType *enum_type,
                    size_t variant, const char *payload) {
    int index = cpp_find_enum_type(gen, enum_type);
    FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
    FreyaIrEnumVariant *entry =
        (FreyaIrEnumVariant *)freya_vec_get(&decl->variants, variant);
    if (entry->payload == NULL) {
        return cpp_format(gen, "en_%d{%zu, std::monostate{}}", index,
                          variant);
    }
    return cpp_format(
        gen,
        "en_%d{%zu, typename en_%d::Payload(std::in_place_index<%zu>, "
        "%s)}",
        index, variant, index, variant, payload);
}

const FreyaIrTraitDecl *cpp_find_trait(Codegen *gen, const char *name) {
    size_t i;
    if (name == NULL) return NULL;
    for (i = 0; i < gen->program->traits.count; i++) {
        const FreyaIrTraitDecl *decl =
            (const FreyaIrTraitDecl *)freya_vec_get(
                &gen->program->traits, i);
        if (strcmp(decl->name, name) == 0) return decl;
    }
    return NULL;
}

FreyaIrType *cpp_substitute_type(Codegen *gen, FreyaIrType *type,
                               FreyaVec *params, FreyaVec *args) {
    FreyaIrType *copy;
    size_t i;
    if (type == NULL) return NULL;
    if (type->kind == FREYA_TYPE_PARAM && type->struct_name != NULL) {
        for (i = 0; i < params->count && i < args->count; i++) {
            FreyaIrTypeParam *param = (FreyaIrTypeParam *)freya_vec_get(
                params, i);
            if (strcmp(param->name, type->struct_name) == 0) {
                return *(FreyaIrType **)freya_vec_get(args, i);
            }
        }
        return type;
    }
    copy = (FreyaIrType *)freya_arena_alloc(gen->arena, sizeof *copy);
    *copy = *type;
    copy->elem = cpp_substitute_type(gen, type->elem, params, args);
    copy->return_type =
        cpp_substitute_type(gen, type->return_type, params, args);
    freya_vec_init(&copy->type_args, sizeof(FreyaIrType *));
    for (i = 0; i < type->type_args.count; i++) {
        FREYA_VEC_PUSH(gen->arena, &copy->type_args, FreyaIrType *,
                       cpp_substitute_type(
                           gen,
                           *(FreyaIrType **)freya_vec_get(
                               &type->type_args, i),
                           params, args));
    }
    freya_vec_init(&copy->params, sizeof(FreyaIrType *));
    for (i = 0; i < type->params.count; i++) {
        FREYA_VEC_PUSH(gen->arena, &copy->params, FreyaIrType *,
                       cpp_substitute_type(
                           gen,
                           *(FreyaIrType **)freya_vec_get(&type->params,
                                                        i),
                           params, args));
    }
    return copy;
}

typedef struct {
    CppDynMethod *items;
    size_t count;
    size_t capacity;
    const char *seen[64];
    size_t seen_count;
} DynFlatten;

static void dyn_flatten_trait(Codegen *gen, DynFlatten *flat,
                              const FreyaIrTraitDecl *trait,
                              FreyaVec *args, int depth) {
    size_t i;
    size_t j;
    if (trait == NULL || depth > 32) return;
    for (i = 0; i < flat->seen_count; i++) {
        if (strcmp(flat->seen[i], trait->name) == 0) return;
    }
    if (flat->seen_count < 64) {
        flat->seen[flat->seen_count++] = trait->name;
    }
    /* Supertrait methods first, with this trait's arguments
       substituted into the supertrait bound. */
    for (i = 0; i < trait->supertraits.count; i++) {
        FreyaIrBound *bound = (FreyaIrBound *)freya_vec_get(
            &trait->supertraits, i);
        const FreyaIrTraitDecl *super =
            cpp_find_trait(gen, bound->trait_name);
        FreyaVec super_args;
        freya_vec_init(&super_args, sizeof(FreyaIrType *));
        for (j = 0; j < bound->type_args.count; j++) {
            FREYA_VEC_PUSH(
                gen->arena, &super_args, FreyaIrType *,
                cpp_substitute_type(
                    gen,
                    *(FreyaIrType **)freya_vec_get(&bound->type_args, j),
                    (FreyaVec *)&trait->type_params, args));
        }
        dyn_flatten_trait(gen, flat, super, &super_args, depth + 1);
    }
    for (i = 0; i < trait->methods.count; i++) {
        FreyaIrFunction *method = (FreyaIrFunction *)freya_vec_get(
            &trait->methods, i);
        CppDynMethod entry;
        size_t p;
        memset(&entry, 0, sizeof entry);
        entry.method = method;
        entry.trait_name = trait->name;
        entry.return_type = cpp_substitute_type(
            gen, method->return_type,
            (FreyaVec *)&trait->type_params, args);
        if (method->params.count > 0) {
            FreyaIrParam *self =
                (FreyaIrParam *)freya_vec_get(&method->params, 0);
            entry.mutable_self = self->is_mutable;
            entry.param_count = method->params.count - 1;
            entry.param_types = (FreyaIrType **)freya_arena_alloc(
                gen->arena,
                (entry.param_count == 0 ? 1 : entry.param_count) *
                    sizeof(FreyaIrType *));
            for (p = 0; p < entry.param_count; p++) {
                FreyaIrParam *param = (FreyaIrParam *)freya_vec_get(
                    &method->params, p + 1);
                entry.param_types[p] = cpp_substitute_type(
                    gen, param->type,
                    (FreyaVec *)&trait->type_params, args);
            }
        }
        if (flat->count == flat->capacity) {
            flat->capacity =
                flat->capacity == 0 ? 8 : flat->capacity * 2;
            flat->items = (CppDynMethod *)realloc(
                flat->items, flat->capacity * sizeof *flat->items);
            if (flat->items == NULL) {
                fputs("freya: error[E1008]: out of memory\n", stderr);
                exit(2);
            }
        }
        flat->items[flat->count++] = entry;
    }
}

size_t cpp_dyn_methods(Codegen *gen, FreyaIrType *dyn_type,
                       CppDynMethod **out) {
    DynFlatten flat;
    const FreyaIrTraitDecl *trait =
        cpp_find_trait(gen, dyn_type->struct_name);
    memset(&flat, 0, sizeof flat);
    dyn_flatten_trait(gen, &flat, trait, &dyn_type->type_args, 0);
    *out = flat.items;
    return flat.count;
}

/* ----------------------------------------------------------------
   Reachability. Only declarations reachable from main are
   generated, so an unsupported primitive in an unused std
   function never rejects a program that does not call it.
   ---------------------------------------------------------------- */

