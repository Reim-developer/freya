#include "checker/internal.h"

/* Shared type construction helpers and function references.
   Anonymous functions live in checker_lambda.c and builtin
   core methods in checker_core_method.c. */

FreyaType *freya_checker_array_of(FreyaChecker *checker, FreyaType *elem,
                           FreyaSpan span) {
    FreyaType *type = make_kind(checker, FREYA_TYPE_ARRAY, span);
    type->elem = elem;
    return type;
}

FreyaType *freya_checker_iterator_of(FreyaChecker *checker, FreyaType *elem,
                              FreyaSpan span) {
    FreyaType *type = make_kind(checker, FREYA_TYPE_ITERATOR, span);
    type->elem = elem;
    return type;
}

FreyaType *freya_checker_generic_of(FreyaChecker *checker, FreyaTypeKind kind,
                             const char *name, FreyaType *a, FreyaType *b,
                             FreyaSpan span) {
    FreyaType *type = make_kind(checker, kind, span);
    type->struct_name = name;
    if (a != NULL) {
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *, a);
    }
    if (b != NULL) {
        FREYA_VEC_PUSH(checker->arena, &type->type_args, FreyaType *, b);
    }
    return type;
}

FreyaType *freya_checker_option_of(FreyaChecker *checker, FreyaType *elem,
                            FreyaSpan span) {
    return freya_checker_generic_of(checker, FREYA_TYPE_ENUM,
                                    "Maybe", elem, NULL, span);
}

FreyaType *freya_checker_pair_of(FreyaChecker *checker,
                                 FreyaType *a, FreyaType *b,
                          FreyaSpan span) {
    return freya_checker_generic_of(checker, FREYA_TYPE_STRUCT,
                                    "Pair", a, b, span);
}

static FreyaType *type_with_binding_mode(FreyaChecker *checker,
                                         FreyaType *type,
                                         int is_mutable,
                                         int is_reference) {
    FreyaType *result;
    if (type == NULL) {
        return NULL;
    }
    result = make_kind(checker, type->kind, type->span);
    *result = *type;
    result->binding_is_mutable = is_mutable;
    result->binding_is_reference = is_reference;
    return result;
}

FreyaType *freya_checker_function_type(FreyaChecker *checker,
                                       const FreyaFunction *function,
                                       const FreyaVec *type_args) {
    FreyaType *type = make_kind(checker, FREYA_TYPE_FUNCTION, function->span);
    size_t i;
    for (i = 0; i < function->params.count; i++) {
        FreyaType *param =
            ((const FreyaParam *)freya_vec_get(&function->params, i))->type;
        if (type_args != NULL && function->type_params.count > 0 &&
            type_args->count == function->type_params.count) {
            param = freya_checker_substitute_type(
                checker, param, &function->type_params, type_args);
        }
        param = type_with_binding_mode(
            checker, param,
            ((const FreyaParam *)freya_vec_get(&function->params, i))
                ->is_mutable,
            ((const FreyaParam *)freya_vec_get(&function->params, i))
                ->is_reference);
        if (((const FreyaParam *)freya_vec_get(&function->params, i))
                ->is_variadic) {
            /* A variadic function as a value takes the collected
               array explicitly: Function(IMMUTABLE VALUE T[]) for values: T... */
            param = freya_checker_array_of(checker, param, function->span);
            param->binding_is_mutable =
                ((const FreyaParam *)freya_vec_get(
                     &function->params, i))->is_mutable;
            param->binding_is_reference =
                ((const FreyaParam *)freya_vec_get(
                     &function->params, i))->is_reference;
        }
        FREYA_VEC_PUSH(checker->arena, &type->params, FreyaType *, param);
    }
    type->return_type = function->return_type;
    if (type_args != NULL && function->type_params.count > 0 &&
        type_args->count == function->type_params.count) {
        type->return_type = freya_checker_substitute_type(
            checker, type->return_type, &function->type_params, type_args);
    }
    type->return_type = type_with_binding_mode(
        checker, type->return_type, 0,
        function->return_is_reference);
    return type;
}

FreyaType *freya_checker_check_function_ref(FreyaChecker *checker,
                                            FreyaExpr *expr,
                                            FreyaType *expected) {
    const FreyaFunction *function;
    FreyaVec overload_candidates;
    if (expr->module_alias == NULL && expr->text != NULL &&
        freya_checker_overload_candidates(
            checker, expr->text, &overload_candidates) > 0) {
        const FreyaOverloadCandidate *chosen;
        size_t t;
        for (t = 0; t < expr->type_args.count; t++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, t),
                0, "a type argument");
        }
        chosen = freya_checker_select_overload_value(
            checker, expr, &overload_candidates, expr->text,
            expected);
        if (chosen == NULL) {
            return freya_checker_error_type(checker, expr->span);
        }
        function = chosen->function;
        freya_checker_annotation_use_site(
            checker, expr->span, &function->annotations,
            "FUNCTION", expr->text, function->name);
        if (function->is_foreign || function->is_unsafe) {
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "unsafe function '%s' cannot be used as a "
                "value; call it directly inside an unsafe "
                "expression",
                expr->text);
            return freya_checker_error_type(checker, expr->span);
        }
        expr->resolved_name = function->name;
        expr->callee_function = function;
        {
            FreyaType *result = freya_checker_function_type(
                checker, function,
                chosen->type_args.count > 0 ? &chosen->type_args
                                            : NULL);
            freya_checker_validate_type(checker, result, 0,
                                        "a function value");
            return result;
        }
    }
    function = freya_checker_find_function(checker, expr->text);
    size_t i;
    if (expr->module_alias != NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                           expr->module_alias);
        return freya_checker_error_type(checker, expr->span);
    }
    if (function == NULL) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_NAME_UNKNOWN_FUNCTION, "unknown function '%s'",
                           expr->text);
        return freya_checker_error_type(checker, expr->span);
    }
    freya_checker_annotation_use_site(
        checker, expr->span, &function->annotations, "FUNCTION",
        expr->text, function->name);
    if (function->is_foreign) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
            "foreign function '%s' cannot be used as a value; call "
            "it directly inside an unsafe expression",
            expr->text);
        return freya_checker_error_type(checker, expr->span);
    }
    if (function->is_unsafe) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
            "unsafe function '%s' cannot be used as a value; call "
            "it directly inside an unsafe expression",
            expr->text);
        return freya_checker_error_type(checker, expr->span);
    }
    if (function->type_params.count == 0 && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                           "function '%s' is not generic", expr->text);
    }
    if (function->type_params.count > 0 &&
        expr->type_args.count != function->type_params.count) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "generic function '%s' used as a value requires %zu explicit type argument(s), found %zu",
            expr->text, function->type_params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(
            checker, *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
            "a type argument");
    }
    freya_checker_check_bounds(checker, &function->type_params,
                               &expr->type_args, expr->span,
                               function->name);
    expr->resolved_name = function->name;
    expr->callee_function = function;
    {
        FreyaType *result = freya_checker_function_type(
            checker, function, &expr->type_args);
        /* A generic instantiation can put a kind that cannot
           be aliased in a reference position; validate the
           substituted signature, as a direct generic call
           validates its substituted parameter types. */
        freya_checker_validate_type(checker, result, 0,
                                    "a function value");
        return result;
    }
}
