#include "checker/internal.h"

#include <string.h>

/* Call checking: free functions, builtins, assertions. */
/* Internal qualified names join module and member with '.';
   diagnostics show the source form, alias::member. */
static const char *display_qualified_name(char *buffer, size_t size,
                                          const char *name) {
    const char *dot = strrchr(name, '.');
    size_t prefix;
    if (dot == NULL) {
        return name;
    }
    prefix = (size_t)(dot - name);
    if (prefix + strlen(dot + 1) + 3 > size) {
        return name;
    }
    memcpy(buffer, name, prefix);
    buffer[prefix] = ':';
    buffer[prefix + 1] = ':';
    memcpy(buffer + prefix + 2, dot + 1,
           strlen(dot + 1) + 1);
    return buffer;
}
/* A substituted signature type carries spans from the generic
   declaration, possibly in another module; diagnostics about the
   instantiation belong at the call site. */
static void reset_type_spans(FreyaType *type, FreyaSpan span) {
    size_t i;
    if (type == NULL) {
        return;
    }
    type->span = span;
    reset_type_spans(type->elem, span);
    reset_type_spans(type->return_type, span);
    for (i = 0; i < type->params.count; i++) {
        reset_type_spans(
            *(FreyaType **)freya_vec_get(&type->params, i), span);
    }
    for (i = 0; i < type->type_args.count; i++) {
        reset_type_spans(
            *(FreyaType **)freya_vec_get(&type->type_args, i), span);
    }
}
/* Types assert_eq/assert_ne compare structurally: scalars,
   strings, chars, ranges, and arrays, tuples, enums, structs,
   maps, and sets built from them. This is wider than ==, which
   has no array or struct form; the assertion is the explicit
   structural comparison. Function, iterator, void, and bare type
   parameter values have no structural equality. Recursive types
   are accepted coinductively (a declaration already being checked
   is assumed comparable); the runtime comparison is depth-capped
   so cyclic values terminate. */
static int assertable_type(FreyaChecker *checker, const FreyaType *type,
                           const char *const *seen, size_t seen_count) {
    size_t i;
    if (type->kind == FREYA_TYPE_ERROR ||
        freya_kind_is_numeric(type->kind) ||
        type->kind == FREYA_TYPE_BOOL ||
        type->kind == FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_CHAR || type->kind == FREYA_TYPE_PTR ||
        type->kind == FREYA_TYPE_RANGE) {
        return 1;
    }
    if (type->kind == FREYA_TYPE_ARRAY) {
        return assertable_type(checker, type->elem, seen, seen_count);
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (!assertable_type(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i),
                    seen, seen_count)) {
                return 0;
            }
        }
        return 1;
    }
    if (type->kind == FREYA_TYPE_MAP) {
        return type->type_args.count == 2 &&
               assertable_type(
                   checker,
                   *(FreyaType *const *)freya_vec_get(&type->type_args, 0),
                   seen, seen_count) &&
               assertable_type(
                   checker,
                   *(FreyaType *const *)freya_vec_get(&type->type_args, 1),
                   seen, seen_count);
    }
    if (type->kind == FREYA_TYPE_SET) {
        return type->type_args.count == 1 &&
               assertable_type(
                   checker,
                   *(FreyaType *const *)freya_vec_get(&type->type_args, 0),
                   seen, seen_count);
    }
    if (type->kind == FREYA_TYPE_STRUCT ||
        type->kind == FREYA_TYPE_ENUM) {
        const char *seen_next[32];
        if (type->struct_name == NULL || seen_count >= 32) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            seen_next[i] = seen[i];
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], type->struct_name) == 0) {
                return 1;
            }
        }
        seen_next[seen_count] = type->struct_name;
        if (type->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *decl =
                freya_checker_find_struct(checker, type->struct_name);
            if (decl == NULL) {
                return 0;
            }
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, i);
                FreyaType *field_type = field->type;
                if (decl->type_params.count > 0 &&
                    type->type_args.count ==
                        decl->type_params.count) {
                    field_type = freya_checker_substitute_type(
                        checker, field_type, &decl->type_params,
                        &type->type_args);
                }
                if (!assertable_type(checker, field_type, seen_next,
                                     seen_count + 1)) {
                    return 0;
                }
            }
            return 1;
        }
        {
            const FreyaEnumDecl *decl =
                freya_checker_find_enum(checker, type->struct_name);
            if (decl == NULL) {
                return 0;
            }
            for (i = 0; i < decl->variants.count; i++) {
                const FreyaEnumVariant *variant =
                    (const FreyaEnumVariant *)freya_vec_get(
                        &decl->variants, i);
                FreyaType *payload = variant->payload;
                if (payload == NULL) {
                    continue;
                }
                if (decl->type_params.count > 0 &&
                    type->type_args.count ==
                        decl->type_params.count) {
                    payload = freya_checker_substitute_type(
                        checker, payload, &decl->type_params,
                        &type->type_args);
                }
                if (!assertable_type(checker, payload, seen_next,
                                     seen_count + 1)) {
                    return 0;
                }
            }
            return 1;
        }
    }
    return 0;
}


/* Concise currying: a juxtaposition call with fewer arguments
   than parameters becomes an immediately-invoked lambda that
   binds the supplied arguments once and returns a lambda for
   the rest; more arguments than parameters over-apply the
   returned function value. Both rewrite to ordinary calls. */
static FreyaExpr *concise_lambda(FreyaChecker *checker,
                                 FreyaVec *names, FreyaVec *types,
                                 FreyaExpr *body, FreyaSpan span) {
    FreyaExpr *expr = (FreyaExpr *)freya_arena_alloc(
        checker->arena, sizeof *expr);
    FreyaFunction *function = (FreyaFunction *)freya_arena_alloc(
        checker->arena, sizeof *function);
    FreyaStmt *stmt;
    size_t i;
    memset(expr, 0, sizeof *expr);
    memset(function, 0, sizeof *function);
    expr->kind = FREYA_EXPR_LAMBDA;
    expr->span = span;
    expr->core_method = -1;
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dyn_vtable, sizeof(FreyaDynVtableEntry));
    function->name = "<lambda>";
    function->span = span;
    function->is_lambda = 1;
    function->has_body = 1;
    function->return_inferred = 1;
    function->return_type =
        freya_checker_make_type(checker, FREYA_TYPE_ERROR, span);
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    for (i = 0; i < names->count; i++) {
        FreyaParam param;
        memset(&param, 0, sizeof param);
        param.name = *(const char **)freya_vec_get(names, i);
        param.span = span;
        param.type = *(FreyaType **)freya_vec_get(types, i);
        FREYA_VEC_PUSH(checker->arena, &function->params,
                       FreyaParam, param);
    }
    stmt = (FreyaStmt *)freya_arena_alloc(checker->arena,
                                          sizeof *stmt);
    memset(stmt, 0, sizeof *stmt);
    stmt->kind = FREYA_STMT_RETURN;
    stmt->span = span;
    stmt->expr = body;
    freya_vec_init(&stmt->branches, sizeof(FreyaBranch));
    freya_vec_init(&stmt->body, sizeof(FreyaStmt *));
    freya_vec_init(&stmt->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&stmt->select_arms, sizeof(FreyaSelectArm));
    freya_vec_init(&stmt->type_args, sizeof(FreyaType *));
    freya_vec_init(&stmt->bindings, sizeof(FreyaBinding));
    FREYA_VEC_PUSH(checker->arena, &function->body, FreyaStmt *,
                   stmt);
    expr->lambda = function;
    return expr;
}

static FreyaExpr *concise_name(FreyaChecker *checker,
                               const char *name, FreyaSpan span) {
    FreyaExpr *expr = (FreyaExpr *)freya_arena_alloc(
        checker->arena, sizeof *expr);
    memset(expr, 0, sizeof *expr);
    expr->kind = FREYA_EXPR_NAME;
    expr->span = span;
    expr->text = name;
    expr->core_method = -1;
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dyn_vtable, sizeof(FreyaDynVtableEntry));
    return expr;
}

static FreyaExpr *concise_call(FreyaChecker *checker,
                               FreyaExpr *callee, FreyaVec *args,
                               FreyaSpan span) {
    FreyaExpr *expr = (FreyaExpr *)freya_arena_alloc(
        checker->arena, sizeof *expr);
    size_t i;
    memset(expr, 0, sizeof *expr);
    expr->kind = FREYA_EXPR_CALL;
    expr->span = span;
    expr->left = callee;
    expr->core_method = -1;
    expr->concise_application = 1;
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dyn_vtable, sizeof(FreyaDynVtableEntry));
    for (i = 0; i < args->count; i++) {
        FREYA_VEC_PUSH(checker->arena, &expr->args, FreyaExpr *,
                       *(FreyaExpr **)freya_vec_get(args, i));
        FREYA_VEC_PUSH(checker->arena, &expr->arg_names,
                       const char *, NULL);
    }
    return expr;
}

/* Rewrites expr (a concise call) as a curried or over-applied
   ordinary call. param_types covers every parameter. Returns
   1 when rewritten. */
static int concise_rewrite_call(FreyaChecker *checker,
                                FreyaExpr *expr,
                                FreyaVec *param_types) {
    size_t supplied = expr->args.count;
    size_t total = param_types->count;
    size_t i;
    if (!expr->concise_application || supplied == total) {
        return 0;
    }
    for (i = 0; i < expr->arg_names.count; i++) {
        if (*(const char **)freya_vec_get(&expr->arg_names, i) !=
            NULL) {
            return 0;
        }
    }
    if (supplied > total) {
        FreyaVec first;
        FreyaVec rest;
        FreyaExpr *inner;
        freya_vec_init(&first, sizeof(FreyaExpr *));
        freya_vec_init(&rest, sizeof(FreyaExpr *));
        for (i = 0; i < total; i++) {
            FREYA_VEC_PUSH(checker->arena, &first, FreyaExpr *,
                           *(FreyaExpr **)freya_vec_get(
                               &expr->args, i));
        }
        for (i = total; i < supplied; i++) {
            FREYA_VEC_PUSH(checker->arena, &rest, FreyaExpr *,
                           *(FreyaExpr **)freya_vec_get(
                               &expr->args, i));
        }
        inner = concise_call(checker, expr->left, &first,
                             expr->span);
        inner->module_alias = expr->module_alias;
        inner->type_args = expr->type_args;
        *expr = *concise_call(checker, inner, &rest, expr->span);
        return 1;
    }
    {
        FreyaVec outer_names;
        FreyaVec outer_types;
        FreyaVec inner_names;
        FreyaVec inner_types;
        FreyaVec call_args;
        FreyaVec supplied_args;
        FreyaExpr *inner_call;
        FreyaExpr *inner_lambda;
        FreyaExpr *outer_lambda;
        freya_vec_init(&outer_names, sizeof(const char *));
        freya_vec_init(&outer_types, sizeof(FreyaType *));
        freya_vec_init(&inner_names, sizeof(const char *));
        freya_vec_init(&inner_types, sizeof(FreyaType *));
        freya_vec_init(&call_args, sizeof(FreyaExpr *));
        freya_vec_init(&supplied_args, sizeof(FreyaExpr *));
        for (i = 0; i < total; i++) {
            char buffer[32];
            const char *arg_name;
            snprintf(buffer, sizeof buffer, "$c%zu", i);
            arg_name = freya_arena_strdup(checker->arena, buffer);
            FREYA_VEC_PUSH(checker->arena, &call_args, FreyaExpr *,
                           concise_name(checker, arg_name,
                                        expr->span));
            if (i < supplied) {
                FREYA_VEC_PUSH(checker->arena, &outer_names,
                               const char *, arg_name);
                FREYA_VEC_PUSH(
                    checker->arena, &outer_types, FreyaType *,
                    *(FreyaType **)freya_vec_get(param_types, i));
                FREYA_VEC_PUSH(
                    checker->arena, &supplied_args, FreyaExpr *,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i));
            } else {
                FREYA_VEC_PUSH(checker->arena, &inner_names,
                               const char *, arg_name);
                FREYA_VEC_PUSH(
                    checker->arena, &inner_types, FreyaType *,
                    *(FreyaType **)freya_vec_get(param_types, i));
            }
        }
        inner_call = concise_call(checker, expr->left, &call_args,
                                  expr->span);
        inner_call->module_alias = expr->module_alias;
        inner_call->type_args = expr->type_args;
        inner_call->concise_application = 0;
        inner_lambda = concise_lambda(checker, &inner_names,
                                      &inner_types, inner_call,
                                      expr->span);
        outer_lambda = concise_lambda(checker, &outer_names,
                                      &outer_types, inner_lambda,
                                      expr->span);
        *expr = *concise_call(checker, outer_lambda,
                              &supplied_args, expr->span);
        expr->concise_application = 0;
        return 1;
    }
}


/* Concise generic inference: a juxtaposition call to a generic
   function infers its type arguments by unifying declared
   parameter types with argument types. Explicit calls keep
   requiring explicit type arguments. */
static int expr_has_lambda(const FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return 0;
    }
    if (expr->kind == FREYA_EXPR_LAMBDA) {
        return 1;
    }
    if (expr_has_lambda(expr->left) || expr_has_lambda(expr->right)) {
        return 1;
    }
    for (i = 0; i < expr->args.count; i++) {
        if (expr_has_lambda(
                *(FreyaExpr *const *)freya_vec_get(&expr->args, i))) {
            return 1;
        }
    }
    return 0;
}

static void unify_type_param(const FreyaFunction *function,
                             FreyaType **bindings,
                             const FreyaType *declared,
                             const FreyaType *actual) {
    size_t i;
    if (declared == NULL || actual == NULL) {
        return;
    }
    if (declared->kind == FREYA_TYPE_PARAM &&
        declared->struct_name != NULL) {
        for (i = 0; i < function->type_params.count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(
                    &function->type_params, i);
            if (strcmp(param->name, declared->struct_name) == 0 &&
                bindings[i] == NULL &&
                actual->kind != FREYA_TYPE_ERROR) {
                bindings[i] = (FreyaType *)actual;
            }
        }
        return;
    }
    if (declared->kind != actual->kind) {
        return;
    }
    unify_type_param(function, bindings, declared->elem,
                     actual->elem);
    unify_type_param(function, bindings, declared->return_type,
                     actual->return_type);
    for (i = 0; i < declared->params.count &&
                i < actual->params.count;
         i++) {
        unify_type_param(
            function, bindings,
            *(FreyaType *const *)freya_vec_get(&declared->params, i),
            *(FreyaType *const *)freya_vec_get(&actual->params, i));
    }
    for (i = 0; i < declared->type_args.count &&
                i < actual->type_args.count;
         i++) {
        unify_type_param(
            function, bindings,
            *(FreyaType *const *)freya_vec_get(
                &declared->type_args, i),
            *(FreyaType *const *)freya_vec_get(&actual->type_args,
                                               i));
    }
}

static void infer_generic_type_args(FreyaChecker *checker,
                                    FreyaExpr *expr,
                                    const FreyaFunction *function) {
    FreyaType **bindings;
    size_t i;
    if (!expr->concise_application ||
        function->type_params.count == 0 ||
        expr->type_args.count != 0) {
        return;
    }
    bindings = (FreyaType **)freya_arena_alloc(
        checker->arena,
        function->type_params.count * sizeof(FreyaType *));
    memset(bindings, 0,
           function->type_params.count * sizeof(FreyaType *));
    for (i = 0; i < expr->args.count &&
                i < function->params.count;
         i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        const FreyaParam *param =
            (const FreyaParam *)freya_vec_get(&function->params, i);
        FreyaType *actual;
        if (expr_has_lambda(arg) || param->type == NULL) {
            continue;
        }
        actual = freya_checker_check_expr(checker, arg, NULL);
        unify_type_param(function, bindings, param->type, actual);
    }
    for (i = 0; i < function->type_params.count; i++) {
        if (bindings[i] == NULL) {
            return;
        }
    }
    for (i = 0; i < function->type_params.count; i++) {
        FREYA_VEC_PUSH(checker->arena, &expr->type_args,
                       FreyaType *, bindings[i]);
    }
}

FreyaType *freya_checker_check_call(FreyaChecker *checker, FreyaExpr *expr,
                             FreyaType *expected) {
    const char *name = expr->left->text;
    size_t i;
    if (expr->module_alias != NULL &&
        strcmp(expr->module_alias, "builtin") == 0) {
        return freya_checker_check_std_call(checker, expr, expected);
    }
    if (expr->module_alias == NULL && name != NULL &&
        strcmp(name, "channel") == 0 &&
        freya_checker_find_symbol(checker, name) == NULL &&
        freya_checker_find_function(checker, name) == NULL) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_PARSE_REMOVED_SPELLING,
            "removed channel construction",
            "write 'new Channel<T>(capacity)' (capacity 0 is a "
            "rendezvous channel) or 'Channel<T>::unbounded()'",
            "the 'channel<T>(capacity)' construction was "
            "removed; capacity is explicit in "
            "'new Channel<T>(capacity)' and unbounded is "
            "'Channel<T>::unbounded()'");
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (expr->module_alias == NULL &&
        freya_checker_is_plain_builtin(name) &&
        freya_checker_lookup_symbol(checker, name,
                                    expr->left->span) == NULL &&
        freya_checker_find_function(checker, name) == NULL) {
        expr->module_alias = "builtin";
        return freya_checker_check_std_call(checker, expr, expected);
    }
    /* A name bound in scope is a value call whatever its
       type: a local int named like a function is not
       callable (E0503), never an unknown function with
       itself as the did-you-mean. Only an unbound name
       falls through to function and builtin resolution. */
    if (expr->left->kind != FREYA_EXPR_NAME ||
        (expr->module_alias == NULL &&
         freya_checker_lookup_symbol(checker, name,
                                     expr->left->span) != NULL)) {
        FreyaType *callee = freya_checker_check_expr(checker, expr->left, NULL);
        if (callee->kind != FREYA_TYPE_FUNCTION) {
            char name_buffer[160];
            if (callee->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag_ex(checker, expr->span,
                    FREYA_DIAG_ARG_NOT_CALLABLE,
                    "not callable",
                    "only Function values are callable; "
                    "remove the call or bind a function to "
                    "this name",
                     "cannot call a value of type %s; only Function values "
                     "are callable",
                     freya_type_name(callee, name_buffer,
                                     sizeof name_buffer));
            }
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(checker,
                           *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "calling a function value takes no type arguments");
        }
        freya_checker_reject_named_args(checker, expr,
                                        "a function value");
        if (expr->args.count != callee->params.count &&
            concise_rewrite_call(checker, expr, &callee->params)) {
            return freya_checker_check_call(checker, expr, expected);
        }
        if (expr->args.count != callee->params.count) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "function value expects %zu argument(s), found %zu",
                 callee->params.count, expr->args.count);
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaType *param_type = NULL;
            FreyaType *actual;
            if (i < callee->params.count) {
                param_type =
                    *(FreyaType **)freya_vec_get(&callee->params, i);
            }
            actual = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                param_type);
            if (param_type != NULL) {
                freya_checker_expect_type(checker,
                            (*(FreyaExpr **)freya_vec_get(&expr->args, i))->span,
                            param_type, actual, "argument type mismatch");
            }
        }
        return callee->return_type;
    }
    if (expr->module_alias != NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
             expr->module_alias);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (freya_checker_is_builtin_name(name) && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "builtin '%s' is not generic", name);
    }
    if (freya_checker_is_builtin_name(name)) {
        char what[96];
        snprintf(what, sizeof what, "builtin '%s'", name);
        freya_checker_reject_named_args(checker, expr, what);
    }
    if (strcmp(name, "print") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "print expects 1 argument, found %zu", expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
        }
        arg_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (!freya_kind_is_numeric(arg_type->kind) &&
            arg_type->kind != FREYA_TYPE_BOOL &&
            arg_type->kind != FREYA_TYPE_STRING &&
            arg_type->kind != FREYA_TYPE_CHAR &&
            arg_type->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_INVALID,
                "print cannot print a value of type %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
    }
    if (strcmp(name, "len") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_ARG_COUNT, "len expects 1 argument, found %zu",
                 expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_INT, expr->span);
        }
        arg_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (arg_type->kind != FREYA_TYPE_STRING &&
            arg_type->kind != FREYA_TYPE_ARRAY &&
            arg_type->kind != FREYA_TYPE_RANGE &&
            arg_type->kind != FREYA_TYPE_MAP &&
            arg_type->kind != FREYA_TYPE_SET &&
            arg_type->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "len expects a string, array, range, map, or set, "
                 "found %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_INT, expr->span);
    }
    if (strcmp(name, "int") == 0 || strcmp(name, "float") == 0 ||
        strcmp(name, "i32") == 0 || strcmp(name, "u32") == 0 ||
        strcmp(name, "u64") == 0 || strcmp(name, "f32") == 0 ||
        strcmp(name, "char") == 0) {
        FreyaType *arg_type;
        FreyaTypeKind target = strcmp(name, "int") == 0   ? FREYA_TYPE_INT
                               : strcmp(name, "float") == 0
                                   ? FREYA_TYPE_FLOAT
                               : strcmp(name, "i32") == 0 ? FREYA_TYPE_I32
                               : strcmp(name, "u32") == 0 ? FREYA_TYPE_U32
                               : strcmp(name, "u64") == 0 ? FREYA_TYPE_U64
                               : strcmp(name, "char") == 0
                                   ? FREYA_TYPE_CHAR
                                   : FREYA_TYPE_F32;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_ARG_COUNT, "%s expects 1 argument, found %zu",
                 name, expr->args.count);
            return freya_checker_make_type(checker, target, expr->span);
        }
        arg_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if ((!freya_kind_is_numeric(arg_type->kind) &&
             !(target == FREYA_TYPE_INT &&
               arg_type->kind == FREYA_TYPE_CHAR) &&
             !(target == FREYA_TYPE_CHAR &&
               arg_type->kind == FREYA_TYPE_INT)) &&
            arg_type->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_MISMATCH, "cannot convert %s to %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer),
                 name);
        }
        return freya_checker_make_type(checker, target, expr->span);
    }
    if (strcmp(name, "assert") == 0) {
        FreyaType *condition;
        if (expr->args.count < 1 || expr->args.count > 2) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "assert expects 1 or 2 argument(s), found %zu",
                 expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
        }
        condition = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "assert condition must be bool");
        }
        if (expr->args.count == 2) {
            FreyaType *message = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1), NULL);
            if (message->kind != FREYA_TYPE_STRING &&
                message->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "assert message must be string");
            }
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
    }
    if (strcmp(name, "assert_eq") == 0 ||
        strcmp(name, "assert_ne") == 0) {
        FreyaType *actual;
        FreyaType *expected_type;
        if (expr->args.count < 2 || expr->args.count > 3) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "%s expects 2 or 3 argument(s), found %zu", name,
                 expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                           expr->span);
        }
        actual = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        expected_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
            actual);
        if (actual->kind != FREYA_TYPE_ERROR &&
            expected_type->kind != FREYA_TYPE_ERROR &&
            (!freya_type_equal(actual, expected_type) ||
             !assertable_type(checker, actual, NULL, 0))) {
            char actual_name[160];
            char expected_name[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                "%s requires two values of the same comparable type "
                "(scalar, string, range, or arrays, tuples, enums, "
                "structs, maps, and sets built from them), found %s "
                "and %s",
                name,
                freya_type_name(actual, actual_name,
                                sizeof actual_name),
                freya_type_name(expected_type, expected_name,
                                sizeof expected_name));
        }
        if (expr->args.count == 3) {
            FreyaType *message = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 2),
                NULL);
            if (message->kind != FREYA_TYPE_STRING &&
                message->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "%s message must be string", name);
            }
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    }
    if (strcmp(name, "assert_true") == 0 ||
        strcmp(name, "assert_false") == 0) {
        FreyaType *condition;
        if (expr->args.count < 1 || expr->args.count > 2) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "%s expects 1 or 2 argument(s), found %zu", name,
                 expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                           expr->span);
        }
        condition = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "%s condition must be bool", name);
        }
        if (expr->args.count == 2) {
            FreyaType *message = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
                NULL);
            if (message->kind != FREYA_TYPE_STRING &&
                message->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "%s message must be string", name);
            }
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                       expr->span);
    }
    if (strcmp(name, "abs") == 0 || strcmp(name, "sqrt") == 0 ||
        strcmp(name, "floor") == 0 || strcmp(name, "ceil") == 0) {
        FreyaType *arg_type;
        int float_only = strcmp(name, "abs") != 0;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "%s expects 1 argument, found %zu", name, expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_FLOAT, expr->span);
        }
        arg_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if ((float_only && !freya_kind_is_float(arg_type->kind)) ||
            (!float_only && !freya_kind_is_numeric(arg_type->kind))) {
            if (arg_type->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                     "%s expects %s", name,
                     float_only ? "a float or f32" : "a numeric value");
            }
            return freya_checker_make_type(checker, FREYA_TYPE_FLOAT, expr->span);
        }
        return arg_type;
    }
    if (strcmp(name, "min") == 0 || strcmp(name, "max") == 0 ||
        strcmp(name, "pow") == 0) {
        FreyaType *left;
        FreyaType *right;
        int float_only = strcmp(name, "pow") == 0;
        if (expr->args.count != 2) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "%s expects 2 arguments, found %zu", name, expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_FLOAT, expr->span);
        }
        left = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        right = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1), left);
        if (!freya_type_equal(left, right) ||
            (float_only && !freya_kind_is_float(left->kind)) ||
            (!float_only && !freya_kind_is_numeric(left->kind))) {
            if (left->kind != FREYA_TYPE_ERROR &&
                right->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_OPERATOR,
                     "%s expects two %s operands", name,
                     float_only ? "float or two f32" : "numeric operands of the same type");
            }
            return freya_checker_make_type(checker, FREYA_TYPE_FLOAT, expr->span);
        }
        return left;
    }
    {
        const FreyaFunction *function = freya_checker_find_function(checker, name);
        if (function == NULL) {
            const char *suggestion =
                freya_checker_suggest_name(checker, name);
            if (suggestion != NULL) {
                char help[192];
                snprintf(help, sizeof help, "did you mean '%s'?",
                         suggestion);
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
                        "not found in this scope",
                    help, "unknown function '%s'", name);
            } else {
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_NAME_UNKNOWN_FUNCTION,
                        "not found in this scope",
                    NULL, "unknown function '%s'", name);
            }
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(checker,
                           *(FreyaExpr **)freya_vec_get(&expr->args, i),
                           NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        expr->callee_function = function;
        freya_checker_annotation_use_site(
            checker, expr->span, &function->annotations,
            "function", name, function->name);
        infer_generic_type_args(checker, expr, function);
        if (function->type_params.count == 0 &&
            expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "function '%s' is not generic",
                 name);
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count != function->type_params.count) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "generic function '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 name, function->type_params.count,
                 expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        if (expr->type_args.count ==
            function->type_params.count) {
            freya_checker_check_bounds(
                checker, &function->type_params,
                &expr->type_args, expr->span, name);
        }
        if (expr->concise_application &&
            !function->is_extern && !function->is_unsafe &&
            (function->type_params.count == 0 ||
             expr->type_args.count ==
                 function->type_params.count)) {
            int curriable = 1;
            FreyaVec param_types;
            size_t p;
            freya_vec_init(&param_types, sizeof(FreyaType *));
            for (p = 0; p < function->params.count; p++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &function->params, p);
                if (param->is_variadic ||
                    param->default_value != NULL ||
                    param->type == NULL) {
                    curriable = 0;
                }
                FREYA_VEC_PUSH(
                    checker->arena, &param_types, FreyaType *,
                    function->type_params.count > 0
                        ? freya_checker_substitute_type(
                              checker, param->type,
                              &function->type_params,
                              &expr->type_args)
                        : param->type);
            }
            if (curriable &&
                concise_rewrite_call(checker, expr,
                                     &param_types)) {
                return freya_checker_check_call(checker, expr,
                                                expected);
            }
        }
        if (function->is_unsafe && !checker->in_unsafe) {
            char display[192];
            const char *shown =
                display_qualified_name(display, sizeof display, name);
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "call to unsafe function '%s' is outside an unsafe "
                "expression; write unsafe %s(...) at the unsafe "
                "boundary",
                shown, shown);
        }
        if (function->is_extern && !checker->in_unsafe) {
            char display[192];
            const char *shown =
                display_qualified_name(display, sizeof display, name);
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "call to extern function '%s' is outside an unsafe "
                "expression; write unsafe %s(...) at the FFI "
                "boundary",
                shown, shown);
        }
        if (function->is_extern_variadic) {
            /* Fixed parameters check against their declared
               types; the variadic tail accepts scalar C types
               with default promotions (f32 promotes to double
               at the boundary). Named arguments have no C
               meaning here. */
            size_t fixed = function->params.count;
            size_t int_count = 0;
            size_t float_count = 0;
            freya_checker_reject_named_args(checker, expr,
                                            "an extern function");
            if (expr->args.count < fixed) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_ARG_COUNT,
                    "extern function '%s' expects at least %zu "
                    "argument(s), found %zu",
                    name, fixed, expr->args.count);
            }
            if (expr->args.count > 8) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_FFI_SIGNATURE,
                    "variadic extern call to '%s' has %zu "
                    "arguments; the FFI supports at most 8",
                    name, expr->args.count);
            }
            for (i = 0; i < expr->args.count; i++) {
                FreyaExpr *arg =
                    *(FreyaExpr **)freya_vec_get(&expr->args, i);
                FreyaType *actual;
                if (i < fixed) {
                    const FreyaParam *param =
                        (const FreyaParam *)freya_vec_get(
                            &function->params, i);
                    actual = freya_checker_check_expr(
                        checker, arg, param->type);
                    freya_checker_expect_extern_arg(
                        checker, arg->span, param->type, actual);
                } else {
                    actual = freya_checker_check_expr(checker, arg,
                                                      NULL);
                    if (!freya_checker_extern_type_ok(actual, 0) ||
                        actual->kind == FREYA_TYPE_FUNCTION) {
                        char name_buffer[160];
                        freya_checker_diag(
                            checker, arg->span, FREYA_DIAG_FFI_SIGNATURE,
                            "variadic argument to '%s' has type "
                            "%s, which has no C ABI mapping; use "
                            "int, i32, u32, u64, float, f32, "
                            "bool, char, string, or ptr",
                            name,
                            freya_type_name(actual, name_buffer,
                                            sizeof name_buffer));
                    }
                }
                if (actual->kind == FREYA_TYPE_FLOAT ||
                    actual->kind == FREYA_TYPE_F32) {
                    float_count++;
                } else {
                    int_count++;
                }
            }
            if (int_count > 12 || float_count > 8) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_FFI_SIGNATURE,
                    "extern call to '%s' has %zu integer-class "
                    "and %zu float-class arguments; the FFI "
                    "supports at most 12 integer-class "
                    "and 8 float-class",
                    name, int_count, float_count);
            }
        } else {
            freya_checker_normalize_args(checker, expr,
                                         &function->params, 0,
                                         &function->type_params,
                                         &expr->type_args,
                                         "function", name,
                                         function->is_extern);
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count == function->type_params.count) {
            /* The instantiation must itself be well-formed:
               Callback<F> with a concrete F, hashable map keys,
               and the like are checked here, where F is known. */
            FreyaType *result;
            for (i = 0; i < function->params.count; i++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &function->params, i);
                FreyaType *substituted =
                    freya_checker_substitute_type(
                        checker, param->type, &function->type_params,
                        &expr->type_args);
                reset_type_spans(substituted, expr->span);
                freya_checker_validate_type(checker, substituted, 0,
                                            "a parameter");
            }
            result = freya_checker_substitute_type(
                checker, function->return_type,
                &function->type_params, &expr->type_args);
            reset_type_spans(result, expr->span);
            freya_checker_validate_type(checker, result, 1,
                                        "a return type");
            return result;
        }
        if (function->type_params.count > 0) {
            return freya_checker_error_type(checker, expr->span);
        }
        return function->return_type;
    }
}

