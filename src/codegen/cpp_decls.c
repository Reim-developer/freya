#include "codegen/internal.h"

/* Generated declarations: forward declarations, struct, enum, and dyn
   definitions, and function prototypes. */

void cpp_emit_forward_declarations(Codegen *gen) {
    size_t i;
    for (i = 0; i < gen->program->structs.count; i++) {
        if (gen->struct_reachable[i]) {
            cpp_line(gen, "struct st_%zu; // %s", i,
                     cpp_struct_at(gen, (int)i)->name);
        }
    }
    for (i = 0; i < gen->program->enums.count; i++) {
        if (gen->enum_reachable[i]) {
            cpp_line(gen, "struct en_%zu; // %s", i,
                     cpp_enum_at(gen, (int)i)->name);
        }
    }
    for (i = 0; i < gen->dyn_count; i++) {
        cpp_line(gen, "struct dyn_%zu; // dyn %s", i,
                 gen->dyn_types[i]->struct_name);
    }
    /* Hash/eq functors are named in map/set types, so their
       declarations precede every definition that mentions them. */
    for (i = 0; i < gen->hash_types.count; i++) {
        cpp_block_begin(gen, "struct hash_%zu {", i);
        cpp_expr_stmtf(gen, "std::size_t operator()(%s value) const", cpp_const_ref_type(gen, gen->hash_types.items[i]));
        cpp_block_end_with(gen, "};");
        cpp_block_begin(gen, "struct eqh_%zu {", i);
        cpp_expr_stmtf(gen, "bool operator()(%s a, %s b) const", cpp_const_ref_type(gen, gen->hash_types.items[i]), cpp_const_ref_type(gen, gen->hash_types.items[i]));
        cpp_block_end_with(gen, "};");
    }
}

static void collect_dependencies(Codegen *gen, FreyaIrType *type,
                                 int *structs, int *enums,
                                 size_t *struct_count,
                                 size_t *enum_count, int depth) {
    size_t i;
    if (type == NULL || depth > 32) return;
    switch (type->kind) {
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0) structs[(*struct_count)++] = index;
        return;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0) enums[(*enum_count)++] = index;
        return;
    }
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_DYN:
    case FREYA_TYPE_FUNCTION:
    case FREYA_TYPE_CELL:
    case FREYA_TYPE_ITERATOR:
    case FREYA_TYPE_FUTURE:
    case FREYA_TYPE_TASK:
    case FREYA_TYPE_CHANNEL:
    case FREYA_TYPE_JOIN_HANDLE:
    case FREYA_TYPE_CALLBACK:
        return; /* indirection: incomplete types are fine */
    default:
        break;
    }
    collect_dependencies(gen, type->elem, structs, enums, struct_count,
                         enum_count, depth + 1);
    collect_dependencies(gen, type->return_type, structs, enums,
                         struct_count, enum_count, depth + 1);
    for (i = 0; i < type->type_args.count; i++) {
        collect_dependencies(
            gen, *(FreyaIrType **)freya_vec_get(&type->type_args, i),
            structs, enums, struct_count, enum_count, depth + 1);
    }
    for (i = 0; i < type->params.count; i++) {
        collect_dependencies(
            gen, *(FreyaIrType **)freya_vec_get(&type->params, i),
            structs, enums, struct_count, enum_count, depth + 1);
    }
}

static void emit_struct_definition(Codegen *gen, int index);
static void emit_enum_definition(Codegen *gen, int index);
static char *definition_state; /* 0 pending, 1 visiting, 2 done;
                                  structs then enums */
static size_t definition_struct_count;

static void visit_definition(Codegen *gen, int is_enum, int index) {
    size_t slot = is_enum
                      ? definition_struct_count + (size_t)index
                      : (size_t)index;
    int structs[256];
    int enums[256];
    size_t struct_count = 0;
    size_t enum_count = 0;
    size_t i;
    if (definition_state[slot] == 2) return;
    if (definition_state[slot] == 1) {
        cpp_error(gen,
                  is_enum ? cpp_enum_at(gen, index)->span
                          : cpp_struct_at(gen, index)->span,
                              FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support the "
                  "infinitely recursive type '%s'",
                  is_enum ? cpp_enum_at(gen, index)->name
                          : cpp_struct_at(gen, index)->name);
        definition_state[slot] = 2;
        return;
    }
    definition_state[slot] = 1;
    if (is_enum) {
        FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
        for (i = 0; i < decl->variants.count; i++) {
            collect_dependencies(
                gen,
                ((FreyaIrEnumVariant *)freya_vec_get(&decl->variants, i))
                    ->payload,
                structs, enums, &struct_count, &enum_count, 0);
        }
    } else {
        FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
        for (i = 0; i < decl->fields.count; i++) {
            collect_dependencies(
                gen,
                ((FreyaIrStructField *)freya_vec_get(&decl->fields, i))
                    ->type,
                structs, enums, &struct_count, &enum_count, 0);
        }
    }
    for (i = 0; i < struct_count; i++) {
        if (gen->struct_reachable[structs[i]]) {
            visit_definition(gen, 0, structs[i]);
        }
    }
    for (i = 0; i < enum_count; i++) {
        if (gen->enum_reachable[enums[i]]) {
            visit_definition(gen, 1, enums[i]);
        }
    }
    definition_state[slot] = 2;
    if (is_enum) {
        emit_enum_definition(gen, index);
    } else {
        emit_struct_definition(gen, index);
    }
}

static void emit_struct_definition(Codegen *gen, int index) {
    FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
    size_t i;
    cpp_block_begin(gen, "struct st_%d { // %s", index, decl->name);
    for (i = 0; i < decl->fields.count; i++) {
        FreyaIrStructField *field =
            (FreyaIrStructField *)freya_vec_get(&decl->fields, i);
        cpp_line(gen, "%s f_%s{};", cpp_type(gen, field->type),
                 field->name);
    }
    cpp_block_end_with(gen, "};");
    if (decl->is_repr_c) {
        cpp_line(gen,
                 "static_assert(std::is_trivially_copyable_v<st_%d>);",
                 index);
    }
}

static void emit_enum_definition(Codegen *gen, int index) {
    FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
    size_t i;
    CppBuf payload;
    cpp_buf_init(&payload);
    cpp_buf_puts(&payload, "std::variant<");
    for (i = 0; i < decl->variants.count; i++) {
        FreyaIrEnumVariant *variant =
            (FreyaIrEnumVariant *)freya_vec_get(&decl->variants, i);
        if (i > 0) cpp_buf_puts(&payload, ", ");
        if (variant->payload == NULL ||
            variant->payload->kind == FREYA_TYPE_VOID) {
            cpp_buf_puts(&payload, "std::monostate");
        } else {
            cpp_buf_puts(&payload, cpp_type(gen, variant->payload));
        }
    }
    cpp_buf_puts(&payload, ">");
    cpp_block_begin(gen, "struct en_%d { // %s", index, decl->name);
    cpp_assign(gen, "using Payload", payload.data);
    cpp_decl(gen, "int", "tag", "0");
    cpp_expr_stmt(gen, "Payload payload");
    cpp_block_end_with(gen, "};");
    cpp_buf_free(&payload);
}

static void emit_dyn_definition(Codegen *gen, int index) {
    FreyaIrType *type = gen->dyn_types[index];
    CppDynMethod *methods = NULL;
    size_t count = cpp_dyn_methods(gen, type, &methods);
    size_t i;
    cpp_block_begin(gen, "struct dyn_%d { // dyn %s", index,
             type->struct_name);
    cpp_decl(gen, "frt::Shared<void>", "obj", NULL);
    cpp_expr_stmt(gen, "const void* aux = nullptr");
    cpp_decl(gen, "frt::Shared<void>", "aux_owner", NULL);
    cpp_expr_stmt(gen, "const char* concrete_name = \"\"");
    cpp_block_begin(gen, "struct VTable {");
    for (i = 0; i < count; i++) {
        CppBuf params;
        size_t p;
        cpp_buf_init(&params);
        cpp_buf_puts(&params, "void*, const void*");
        for (p = 0; p < methods[i].param_count; p++) {
            cpp_buf_printf(&params, ", %s",
                           cpp_type(gen, methods[i].param_types[p]));
        }
        cpp_line(gen, "%s (*m_%zu)(%s); // %s.%s",
                 cpp_type(gen, methods[i].return_type), i,
                 params.data, methods[i].trait_name,
                 methods[i].method->name);
        cpp_buf_free(&params);
    }
    cpp_expr_stmtf(gen, "dyn_%d (*clone)(const dyn_%d&, frt::DeepCopy&, frt::Span)", index, index);
    cpp_expr_stmt(gen, "frt::JsonOutcome (*to_json)(void*, const void*, int)");
    cpp_block_end_with(gen, "};");
    cpp_assign(gen, "const VTable* vt", "nullptr");
    cpp_block_end_with(gen, "};");
    free(methods);
}

void cpp_emit_definitions(Codegen *gen) {
    size_t i;
    size_t total = gen->program->structs.count +
                   gen->program->enums.count;
    definition_state = (char *)calloc(total == 0 ? 1 : total, 1);
    definition_struct_count = gen->program->structs.count;
    for (i = 0; i < gen->program->structs.count; i++) {
        if (gen->struct_reachable[i]) {
            visit_definition(gen, 0, (int)i);
        }
    }
    for (i = 0; i < gen->program->enums.count; i++) {
        if (gen->enum_reachable[i]) {
            visit_definition(gen, 1, (int)i);
        }
    }
    free(definition_state);
    definition_state = NULL;
    for (i = 0; i < gen->dyn_count; i++) {
        emit_dyn_definition(gen, (int)i);
    }
}

/* A synchronous method receives self by reference: the caller
   passes its self temporary and writes it back to the receiver
   variable on success, matching the VM copy-and-writeback. Async
   and generator methods capture self by value into the frame. */
int cpp_function_self_by_ref(FreyaIrFunction *function) {
    FreyaIrParam *first;
    if (!function->is_method || function->is_async ||
        function->is_generator || function->params.count == 0) {
        return 0;
    }
    first = (FreyaIrParam *)freya_vec_get(&function->params, 0);
    return first->name != NULL && strcmp(first->name, "self") == 0;
}

/* The C++ type one parameter arrives as: a variadic parameter
   is one array argument, a synchronous method self is a
   reference, everything else is by value. Shared by the
   prototype and the definition so they cannot drift. */
char *cpp_param_type(Codegen *gen, FreyaIrFunction *function,
                            size_t index, FreyaIrParam *param) {
    if (param->is_variadic) {
        return cpp_format(gen, "frt::Array<%s>",
                          cpp_type(gen, param->type));
    }
    if (index == 0 && cpp_function_self_by_ref(function)) {
        return cpp_format(gen, "%s&", cpp_type(gen, param->type));
    }
    /* An immutable string parameter arrives by const
       reference: strings are values with no mutating method
       and no impl receiver, a non-mutable parameter cannot be
       assigned, and a captured parameter (excluded here)
       would need its own cell. Async and generator frames
       keep the copy, because a reference would dangle across
       suspension. Extern wrappers keep their C shape. */
    if (!function->is_async && !function->is_generator &&
        !function->is_extern && !param->is_mutable &&
        !param->is_captured && param->type != NULL &&
        param->type->kind == FREYA_TYPE_STRING) {
        return freya_arena_strdup(gen->arena,
                                  "const std::string&");
    }
    return cpp_type(gen, param->type);
}

/* Function signature types, parameters then captures. */
static char *function_param_types(Codegen *gen,
                                  FreyaIrFunction *function) {
    CppBuf buf;
    size_t i;
    int first = 1;
    char *result;
    cpp_buf_init(&buf);
    if (function->is_host) {
        /* The wrapper takes the call-site span first so a
           callback failure reports where the VM reports it. */
        cpp_buf_puts(&buf, "frt::Span");
        first = 0;
    }
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        if (!first) cpp_buf_puts(&buf, ", ");
        first = 0;
        cpp_buf_puts(&buf,
                     cpp_param_type(gen, function, i, param));
    }
    for (i = 0; i < function->captures.count; i++) {
        FreyaIrCapture *capture =
            (FreyaIrCapture *)freya_vec_get(&function->captures, i);
        if (!first) cpp_buf_puts(&buf, ", ");
        first = 0;
        if (capture->is_mutable) {
            cpp_buf_printf(&buf, "frt::Shared<%s>",
                           cpp_type(gen, capture->type));
        } else {
            cpp_buf_puts(&buf, cpp_type(gen, capture->type));
        }
    }
    result = freya_arena_strndup(gen->arena, buf.data == NULL ? "" : buf.data,
                                 buf.length);
    cpp_buf_free(&buf);
    return result;
}

void cpp_emit_function_prototypes(Codegen *gen) {
    size_t i;
    for (i = 0; i < gen->program->functions.count; i++) {
        FreyaIrFunction *function;
        if (!gen->function_reachable[i]) continue;
        function = cpp_function_at(gen, (int)i);
        if (function->is_extern) continue;
        cpp_line(gen, "%s%s fn_%zu(%s); // %s",
                 function->inline_hint > 0 ? "inline "
                 : function->inline_hint < 0 ? "FRT_NOINLINE "
                                              : "",
                 cpp_type(gen, function->return_type), i,
                 function_param_types(gen, function), function->name);
    }
}

/* ----------------------------------------------------------------
   FFI: extern wrappers with lazy symbol loading, and callback
   bridges. A closure passed to C runs through a trampoline that
   captures a Freya runtime error and rethrows it after the extern
   call. Persistent callbacks use a pool of 32 trampoline slots
   per signature, matching the VM in-flight limit.
   ---------------------------------------------------------------- */

