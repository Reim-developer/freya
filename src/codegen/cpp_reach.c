#include "codegen/internal.h"

/* Reachability from main: only reachable declarations are generated,
   so an unused std function never rejects a program. */

static void walk_type(Codegen *gen, FreyaIrType *type);
static void walk_expr(Codegen *gen, FreyaIrExpr *expr);
static void walk_stmt(Codegen *gen, FreyaIrStmt *stmt);
static void walk_block(Codegen *gen, FreyaVec *body);
void cpp_mark_function(Codegen *gen, int index);

/* Primitives whose generated code calls the support engine
   in the bundled archive: crypto hashes, TCP and TLS
   server sockets, HTTP/HTTPS requests, and child
   processes. Reaching one embeds the net runtime template,
   reports the archive need, and adds the explicit
   sibling-archive compile command to the generated header;
   crypto.random_bytes stays in the embedded runtime and
   needs no archive. */
static int std_needs_net_support(FreyaStdFn id) {
    switch (id) {
    case FREYA_STD_CRYPTO_SHA256:
    case FREYA_STD_CRYPTO_HMAC_SHA256:
    case FREYA_STD_CRYPTO_SHA256_FILE:
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_READ_BYTES:
    case FREYA_STD_TCP_WRITE_BYTES:
    case FREYA_STD_TCP_CLOSE:
    case FREYA_STD_TLS_LISTEN:
    case FREYA_STD_TLS_ACCEPT:
    case FREYA_STD_TLS_READ:
    case FREYA_STD_TLS_WRITE:
    case FREYA_STD_TLS_READ_BYTES:
    case FREYA_STD_TLS_WRITE_BYTES:
    case FREYA_STD_TLS_CLOSE:
    case FREYA_STD_TCP_LOCAL_PORT:
    case FREYA_STD_TLS_LOCAL_PORT:
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_ASYNC_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL:
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL:
    case FREYA_STD_PROCESS_COMMAND:
    case FREYA_STD_PROCESS_SPAWN:
    case FREYA_STD_PROCESS_SPAWN_PIPED:
    case FREYA_STD_PROCESS_WRITE_STDIN:
    case FREYA_STD_PROCESS_READ_PIPE:
    case FREYA_STD_PROCESS_CLOSE_STDIN:
    case FREYA_STD_PROCESS_WAIT:
    case FREYA_STD_PROCESS_KILL:
    case FREYA_STD_PROCESS_ID:
        return 1;
    default:
        return 0;
    }
}

static void walk_type(Codegen *gen, FreyaIrType *type) {
    size_t i;
    if (type == NULL) return;
    switch (type->kind) {
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0 && !gen->struct_reachable[index]) {
            FreyaIrStructDecl *decl = cpp_struct_at(gen, index);
            gen->struct_reachable[index] = 1;
            for (i = 0; i < decl->fields.count; i++) {
                walk_type(gen, ((FreyaIrStructField *)freya_vec_get(
                                    &decl->fields, i))
                                   ->type);
            }
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0 && !gen->enum_reachable[index]) {
            FreyaIrEnumDecl *decl = cpp_enum_at(gen, index);
            gen->enum_reachable[index] = 1;
            for (i = 0; i < decl->variants.count; i++) {
                walk_type(gen, ((FreyaIrEnumVariant *)freya_vec_get(
                                    &decl->variants, i))
                                   ->payload);
            }
        }
        break;
    }
    case FREYA_TYPE_DYN: {
        CppDynMethod *methods = NULL;
        size_t count;
        cpp_dyn_index(gen, type);
        count = cpp_dyn_methods(gen, type, &methods);
        for (i = 0; i < count; i++) {
            size_t p;
            walk_type(gen, methods[i].return_type);
            for (p = 0; p < methods[i].param_count; p++) {
                walk_type(gen, methods[i].param_types[p]);
            }
        }
        free(methods);
        break;
    }
    case FREYA_TYPE_CALLBACK:
        if (type->elem != NULL) {
            cpp_demand_callback(gen, type->elem);
        }
        break;
    default:
        break;
    }
    walk_type(gen, type->elem);
    walk_type(gen, type->return_type);
    for (i = 0; i < type->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaIrType **)freya_vec_get(&type->type_args, i));
    }
    for (i = 0; i < type->params.count; i++) {
        walk_type(gen,
                  *(FreyaIrType **)freya_vec_get(&type->params, i));
    }
}

static void walk_pattern(Codegen *gen, FreyaIrPattern *pattern) {
    size_t i;
    if (pattern == NULL) return;
    walk_type(gen, pattern->type);
    walk_pattern(gen, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        walk_pattern(gen, ((FreyaIrPatternField *)freya_vec_get(
                               &pattern->fields, i))
                              ->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        walk_pattern(gen, *(FreyaIrPattern **)freya_vec_get(
                              &pattern->elems, i));
    }
}

static void walk_expr(Codegen *gen, FreyaIrExpr *expr) {
    size_t i;
    if (expr == NULL) return;
    walk_type(gen, expr->type);
    walk_type(gen, expr->try_return);
    walk_type(gen, expr->reflect_type);
    for (i = 0; i < expr->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaIrType **)freya_vec_get(&expr->type_args, i));
    }
    switch (expr->kind) {
    case FREYA_EXPR_MACRO_CALL:
        cpp_error(gen, expr->span, FREYA_DIAG_CODEGEN_UNSUPPORTED,
                  "C++ code generation does not support the "
                  "unexpanded macro call '%s'",
                  expr->text != NULL ? expr->text : "?");
        break;
    case FREYA_EXPR_CALL: {
        if (std_needs_net_support(expr->std_id)) {
            gen->uses_net_support = 1;
        }
        if (expr->std_id == FREYA_STD_REFLECT_TYPE_NAMES ||
            expr->std_id == FREYA_STD_REFLECT_TYPE_INFO) {
            gen->uses_reflect_registry = 1;
        }
        if (expr->std_id == FREYA_STD_JSON_PARSE ||
            expr->std_id == FREYA_STD_JSON_STRINGIFY ||
            expr->std_id == FREYA_STD_REFLECT_TYPE_NAMES ||
            expr->std_id == FREYA_STD_REFLECT_TYPE_INFO ||
            expr->std_id == FREYA_STD_REFLECT_GET_FIELD ||
            expr->std_id == FREYA_STD_REFLECT_CALL_DYN ||
            expr->std_id == FREYA_STD_REFLECT_TO_JSON ||
            expr->std_id == FREYA_STD_REFLECT_FROM_JSON) {
            gen->uses_json_converters = 1;
        }
        if (expr->left != NULL &&
            expr->left->kind == FREYA_EXPR_NAME &&
            expr->std_id == FREYA_STD_NONE) {
            int index = cpp_find_function(gen, expr->left->text);
            if (index >= 0) cpp_mark_function(gen, index);
        }
        break;
    }
    case FREYA_EXPR_METHOD_CALL:
    case FREYA_EXPR_BINARY:
    case FREYA_EXPR_UNARY:
        if (expr->resolved_name != NULL) {
            int index = cpp_find_function(gen, expr->resolved_name);
            if (index >= 0) cpp_mark_function(gen, index);
        }
        break;
    case FREYA_EXPR_LAMBDA:
    case FREYA_EXPR_FUNCTION_REF: {
        const char *name = expr->resolved_name != NULL
                               ? expr->resolved_name
                               : expr->text;
        int index = cpp_find_function(gen, name);
        if (index >= 0) cpp_mark_function(gen, index);
        break;
    }
    case FREYA_EXPR_DYN_COERCE:
        for (i = 0; i < expr->dyn_vtable.count; i++) {
            FreyaIrDynVtableEntry *entry =
                (FreyaIrDynVtableEntry *)freya_vec_get(
                    &expr->dyn_vtable, i);
            size_t a;
            if (expr->dyn_mode == FREYA_DYN_CONCRETE ||
                expr->dyn_mode == FREYA_DYN_ABSTRACT) {
                int index = cpp_find_function(gen, entry->name);
                if (index >= 0) cpp_mark_function(gen, index);
            }
            for (a = 0; a < entry->type_args.count; a++) {
                walk_type(gen, *(FreyaIrType **)freya_vec_get(
                                   &entry->type_args, a));
            }
        }
        break;
    case FREYA_EXPR_NAME: {
        const FreyaIrConstDecl *decl = cpp_find_constant(
            gen, expr->resolved_name != NULL ? expr->resolved_name
                                             : expr->text);
        if (decl != NULL) {
            walk_type(gen, decl->type);
            walk_expr(gen, decl->value);
        }
        break;
    }
    default:
        break;
    }
    walk_expr(gen, expr->left);
    walk_expr(gen, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        walk_expr(gen, *(FreyaIrExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        walk_expr(gen, ((FreyaIrFieldInit *)freya_vec_get(&expr->fields,
                                                        i))
                           ->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaIrMatchArm *arm =
            (FreyaIrMatchArm *)freya_vec_get(&expr->arms, i);
        walk_pattern(gen, arm->pattern);
        walk_expr(gen, arm->guard);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
    for (i = 0; i < expr->captures.count; i++) {
        walk_type(gen, ((FreyaIrCapture *)freya_vec_get(&expr->captures,
                                                      i))
                           ->type);
    }
}

static void walk_stmt(Codegen *gen, FreyaIrStmt *stmt) {
    size_t i;
    walk_type(gen, stmt->declared);
    for (i = 0; i < stmt->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaIrType **)freya_vec_get(&stmt->type_args, i));
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        walk_type(gen, ((FreyaIrBinding *)freya_vec_get(
                            &stmt->bindings, i))
                           ->type);
    }
    if (stmt->resolved_name != NULL) {
        int index = cpp_find_function(gen, stmt->resolved_name);
        if (index >= 0) cpp_mark_function(gen, index);
    }
    walk_expr(gen, stmt->expr);
    walk_expr(gen, stmt->target);
    walk_expr(gen, stmt->range_end);
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaIrBranch *branch =
            (FreyaIrBranch *)freya_vec_get(&stmt->branches, i);
        walk_expr(gen, branch->condition);
        walk_block(gen, &branch->body);
    }
    walk_block(gen, &stmt->body);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaIrMatchArm *arm =
            (FreyaIrMatchArm *)freya_vec_get(&stmt->arms, i);
        walk_pattern(gen, arm->pattern);
        walk_expr(gen, arm->guard);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaIrSelectArm *arm = (FreyaIrSelectArm *)freya_vec_get(
            &stmt->select_arms, i);
        walk_type(gen, arm->binding_type);
        walk_expr(gen, arm->channel);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
}

static void walk_block(Codegen *gen, FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        walk_stmt(gen, *(FreyaIrStmt **)freya_vec_get(body, i));
    }
}

void cpp_mark_function(Codegen *gen, int index) {
    FreyaIrFunction *function;
    const char *saved_file;
    size_t i;
    if (index < 0 || gen->function_reachable[index]) return;
    gen->function_reachable[index] = 1;
    function = cpp_function_at(gen, index);
    if (function->is_host) {
        /* A reachable host function generates a wrapper that
           calls the callback the host program registers by
           name; see cpp_host.c. Its signature types must
           cross as embedding value trees. */
        gen->uses_host = 1;
        gen->host_slot_count++;
        saved_file = gen->current_file;
        gen->current_file = function->file;
        walk_type(gen, function->return_type);
        cpp_demand_host(gen, function->return_type,
                        function->span);
        for (i = 0; i < function->params.count; i++) {
            FreyaIrParam *param =
                (FreyaIrParam *)freya_vec_get(&function->params, i);
            walk_type(gen, param->type);
            cpp_demand_host(gen, param->type, function->span);
        }
        gen->current_file = saved_file;
        return;
    }
    saved_file = gen->current_file;
    gen->current_file = function->file;
    walk_type(gen, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        FreyaIrParam *param =
            (FreyaIrParam *)freya_vec_get(&function->params, i);
        walk_type(gen, param->type);
        if (function->is_extern &&
            param->type->kind == FREYA_TYPE_FUNCTION) {
            cpp_demand_callback(gen, param->type);
        }
        walk_expr(gen, param->default_value);
    }
    for (i = 0; i < function->captures.count; i++) {
        walk_type(gen, ((FreyaIrCapture *)freya_vec_get(
                            &function->captures, i))
                           ->type);
    }
    walk_block(gen, &function->body);
    gen->current_file = saved_file;
}

/* ----------------------------------------------------------------
   Declarations: forward declarations, then struct/enum/dyn
   definitions in by-value dependency order.
   ---------------------------------------------------------------- */

