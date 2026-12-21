#include "codegen/internal.h"

/* Reachability from main: only reachable declarations are generated,
   so an unused std function never rejects a program. */

static void walk_type(Codegen *gen, FreyaType *type);
static void walk_expr(Codegen *gen, FreyaExpr *expr);
static void walk_stmt(Codegen *gen, FreyaStmt *stmt);
static void walk_block(Codegen *gen, FreyaVec *body);
void cpp_mark_function(Codegen *gen, int index);

static const char *unsupported_std_name(FreyaStdFn id) {
    switch (id) {
    case FREYA_STD_CRYPTO_SHA256:
        return "crypto.sha256";
    case FREYA_STD_CRYPTO_HMAC_SHA256:
        return "crypto.hmac_sha256";
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_CLOSE:
        return "std/tcp sockets";
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_ASYNC_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL:
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL:
        return "std/https HTTP requests";
    default:
        return NULL;
    }
}

static void walk_type(Codegen *gen, FreyaType *type) {
    size_t i;
    if (type == NULL) return;
    switch (type->kind) {
    case FREYA_TYPE_STRUCT: {
        int index = cpp_find_struct_type(gen, type);
        if (index >= 0 && !gen->struct_reachable[index]) {
            FreyaStructDecl *decl = cpp_struct_at(gen, index);
            gen->struct_reachable[index] = 1;
            for (i = 0; i < decl->fields.count; i++) {
                walk_type(gen, ((FreyaStructField *)freya_vec_get(
                                    &decl->fields, i))
                                   ->type);
            }
        }
        break;
    }
    case FREYA_TYPE_ENUM: {
        int index = cpp_find_enum_type(gen, type);
        if (index >= 0 && !gen->enum_reachable[index]) {
            FreyaEnumDecl *decl = cpp_enum_at(gen, index);
            gen->enum_reachable[index] = 1;
            for (i = 0; i < decl->variants.count; i++) {
                walk_type(gen, ((FreyaEnumVariant *)freya_vec_get(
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
    default:
        break;
    }
    walk_type(gen, type->elem);
    walk_type(gen, type->return_type);
    for (i = 0; i < type->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&type->type_args, i));
    }
    for (i = 0; i < type->params.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&type->params, i));
    }
}

static void walk_pattern(Codegen *gen, FreyaPattern *pattern) {
    size_t i;
    if (pattern == NULL) return;
    walk_type(gen, pattern->type);
    walk_pattern(gen, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        walk_pattern(gen, ((FreyaPatternField *)freya_vec_get(
                               &pattern->fields, i))
                              ->pattern);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        walk_pattern(gen, *(FreyaPattern **)freya_vec_get(
                              &pattern->elems, i));
    }
}

static void walk_expr(Codegen *gen, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) return;
    walk_type(gen, expr->type);
    walk_type(gen, expr->try_return);
    walk_type(gen, expr->reflect_type);
    for (i = 0; i < expr->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    switch (expr->kind) {
    case FREYA_EXPR_MACRO_CALL:
        cpp_error(gen, expr->span,
                  "C++ code generation does not support the "
                  "unexpanded macro call '%s'",
                  expr->text != NULL ? expr->text : "?");
        break;
    case FREYA_EXPR_CALL: {
        const char *unsupported = unsupported_std_name(expr->std_id);
        if (unsupported != NULL) {
            cpp_error(gen, expr->span,
                      "C++ code generation does not support %s: "
                      "generated programs are a single C++20 file "
                      "and link no TLS, HTTP or cryptography "
                      "library, and that code is never hand-rolled",
                      unsupported);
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
            FreyaDynVtableEntry *entry =
                (FreyaDynVtableEntry *)freya_vec_get(
                    &expr->dyn_vtable, i);
            size_t a;
            if (expr->dyn_mode == FREYA_DYN_CONCRETE ||
                expr->dyn_mode == FREYA_DYN_ABSTRACT) {
                int index = cpp_find_function(gen, entry->name);
                if (index >= 0) cpp_mark_function(gen, index);
            }
            for (a = 0; a < entry->type_args.count; a++) {
                walk_type(gen, *(FreyaType **)freya_vec_get(
                                   &entry->type_args, a));
            }
        }
        break;
    case FREYA_EXPR_NAME: {
        const FreyaConstDecl *decl = cpp_find_constant(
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
        walk_expr(gen, *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        walk_expr(gen, ((FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                        i))
                           ->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        walk_pattern(gen, arm->pattern);
        walk_expr(gen, arm->guard);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
    for (i = 0; i < expr->captures.count; i++) {
        walk_type(gen, ((FreyaCapture *)freya_vec_get(&expr->captures,
                                                      i))
                           ->type);
    }
}

static void walk_stmt(Codegen *gen, FreyaStmt *stmt) {
    size_t i;
    walk_type(gen, stmt->declared);
    for (i = 0; i < stmt->type_args.count; i++) {
        walk_type(gen,
                  *(FreyaType **)freya_vec_get(&stmt->type_args, i));
    }
    for (i = 0; i < stmt->bindings.count; i++) {
        walk_type(gen, ((FreyaBinding *)freya_vec_get(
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
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        walk_expr(gen, branch->condition);
        walk_block(gen, &branch->body);
    }
    walk_block(gen, &stmt->body);
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        walk_pattern(gen, arm->pattern);
        walk_expr(gen, arm->guard);
        walk_expr(gen, arm->value);
        walk_block(gen, &arm->body);
    }
}

static void walk_block(Codegen *gen, FreyaVec *body) {
    size_t i;
    for (i = 0; i < body->count; i++) {
        walk_stmt(gen, *(FreyaStmt **)freya_vec_get(body, i));
    }
}

void cpp_mark_function(Codegen *gen, int index) {
    FreyaFunction *function;
    const char *saved_file;
    size_t i;
    if (index < 0 || gen->function_reachable[index]) return;
    gen->function_reachable[index] = 1;
    function = cpp_function_at(gen, index);
    if (function->is_host) {
        gen->current_file = function->file;
        cpp_error(gen, function->span,
                  "C++ code generation does not support host "
                  "functions registered through the embedding API");
        return;
    }
    saved_file = gen->current_file;
    gen->current_file = function->file;
    walk_type(gen, function->return_type);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        walk_type(gen, param->type);
        walk_expr(gen, param->default_value);
    }
    for (i = 0; i < function->captures.count; i++) {
        walk_type(gen, ((FreyaCapture *)freya_vec_get(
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

