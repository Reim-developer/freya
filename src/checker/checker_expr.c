#include "checker/internal.h"

/* Expression checking: calls, operators, enum construction,
   match, and method calls. Statement and declaration checking
   lives in checker.c. */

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

static FreyaType *check_call(FreyaChecker *checker, FreyaExpr *expr,
                             FreyaType *expected) {
    const char *name = expr->left->text;
    size_t i;
    if (expr->module_alias != NULL &&
        strcmp(expr->module_alias, "std") == 0) {
        return freya_checker_check_std_call(checker, expr, expected);
    }
    if (expr->left->kind != FREYA_EXPR_NAME ||
        (expr->module_alias == NULL &&
         freya_checker_lookup_symbol(checker, name) != NULL &&
         freya_checker_lookup_symbol(checker, name)->type->kind ==
             FREYA_TYPE_FUNCTION)) {
        FreyaType *callee = freya_checker_check_expr(checker, expr->left, NULL);
        if (callee->kind != FREYA_TYPE_FUNCTION) {
            char name_buffer[160];
            if (callee->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                     "cannot call a value of type %s; only fn values "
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
                 "calling a function value takes no type arguments");
        }
        freya_checker_reject_named_args(checker, expr,
                                        "a function value");
        if (expr->args.count != callee->params.count) {
            freya_checker_diag(checker, expr->span,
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
        freya_checker_diag(checker, expr->span, "unknown module '%s'",
             expr->module_alias);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (freya_checker_is_builtin_name(name) && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span, "builtin '%s' is not generic", name);
    }
    if (freya_checker_is_builtin_name(name)) {
        char what[96];
        snprintf(what, sizeof what, "builtin '%s'", name);
        freya_checker_reject_named_args(checker, expr, what);
    }
    if (strcmp(name, "print") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span,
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
            freya_checker_diag(checker, expr->span, "print cannot print a value of type %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
    }
    if (strcmp(name, "len") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span, "len expects 1 argument, found %zu",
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
            freya_checker_diag(checker, expr->span,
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
            freya_checker_diag(checker, expr->span, "%s expects 1 argument, found %zu",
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
            freya_checker_diag(checker, expr->span, "cannot convert %s to %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer),
                 name);
        }
        return freya_checker_make_type(checker, target, expr->span);
    }
    if (strcmp(name, "assert") == 0) {
        FreyaType *condition;
        if (expr->args.count < 1 || expr->args.count > 2) {
            freya_checker_diag(checker, expr->span,
                 "assert expects 1 or 2 argument(s), found %zu",
                 expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_VOID, expr->span);
        }
        condition = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->span,
                 "assert condition must be bool");
        }
        if (expr->args.count == 2) {
            FreyaType *message = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1), NULL);
            if (message->kind != FREYA_TYPE_STRING &&
                message->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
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
            freya_checker_diag(checker, expr->span,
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
                checker, expr->span,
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
            freya_checker_diag(checker, expr->span,
                 "%s expects 1 or 2 argument(s), found %zu", name,
                 expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                           expr->span);
        }
        condition = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->span,
                 "%s condition must be bool", name);
        }
        if (expr->args.count == 2) {
            FreyaType *message = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
                NULL);
            if (message->kind != FREYA_TYPE_STRING &&
                message->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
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
            freya_checker_diag(checker, expr->span,
                 "%s expects 1 argument, found %zu", name, expr->args.count);
            return freya_checker_make_type(checker, FREYA_TYPE_FLOAT, expr->span);
        }
        arg_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if ((float_only && !freya_kind_is_float(arg_type->kind)) ||
            (!float_only && !freya_kind_is_numeric(arg_type->kind))) {
            if (arg_type->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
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
            freya_checker_diag(checker, expr->span,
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
            freya_checker_diag(checker, expr->span, "unknown function '%s'", name);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(checker,
                           *(FreyaExpr **)freya_vec_get(&expr->args, i),
                           NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (function->type_params.count == 0 &&
            expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span, "function '%s' is not generic",
                 name);
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count != function->type_params.count) {
            freya_checker_diag(checker, expr->span,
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
        freya_checker_check_bounds(checker, &function->type_params,
                                   &expr->type_args, expr->span, name);
        if (function->is_extern && !checker->in_unsafe) {
            freya_checker_diag(
                checker, expr->span,
                "call to extern function '%s' is outside an unsafe "
                "expression; write unsafe %s(...) at the FFI "
                "boundary",
                name, name);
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
                    checker, expr->span,
                    "extern function '%s' expects at least %zu "
                    "argument(s), found %zu",
                    name, fixed, expr->args.count);
            }
            if (expr->args.count > 8) {
                freya_checker_diag(
                    checker, expr->span,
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
                    freya_checker_expect_type(
                        checker, arg->span, param->type, actual,
                        "argument type mismatch");
                } else {
                    actual = freya_checker_check_expr(checker, arg,
                                                      NULL);
                    if (!freya_checker_extern_type_ok(actual, 0) ||
                        actual->kind == FREYA_TYPE_FUNCTION) {
                        char name_buffer[160];
                        freya_checker_diag(
                            checker, arg->span,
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
                    checker, expr->span,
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
                                         "function", name);
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count == function->type_params.count) {
            return freya_checker_substitute_type(checker, function->return_type,
                                   &function->type_params,
                                   &expr->type_args);
        }
        return function->return_type;
    }
}

static int scalar_equality_type(FreyaChecker *checker, const FreyaType *type) {
    size_t i;
    if (freya_kind_is_numeric(type->kind) ||
        type->kind == FREYA_TYPE_BOOL || type->kind == FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_CHAR ||
        type->kind == FREYA_TYPE_RANGE) {
        return 1;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (!scalar_equality_type(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i))) {
                return 0;
            }
        }
        return 1;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaEnumDecl *decl = freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) {
            return 0;
        }
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaEnumVariant *variant =
                (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
            if (variant->payload != NULL) {
                FreyaType *payload = variant->payload;
                if (decl->type_params.count > 0 &&
                    type->type_args.count == decl->type_params.count) {
                    payload = freya_checker_substitute_type(checker, payload,
                                              &decl->type_params,
                                              &type->type_args);
                }
                if (!scalar_equality_type(checker, payload)) {
                    return 0;
                }
            }
        }
        return 1;
    }
    return 0;
}

/* Result type of a binary operator on already-checked operands, or
   an error type with a diagnostic. Shared by binary expressions and
   compound assignment. */
FreyaType *freya_checker_binary_result_type(FreyaChecker *checker, FreyaOp op,
                                     FreyaType *left, FreyaType *right,
                                     FreyaSpan span) {
    char left_name[160];
    char right_name[160];
    if (left->kind == FREYA_TYPE_ERROR || right->kind == FREYA_TYPE_ERROR) {
        return freya_checker_error_type(checker, span);
    }
    switch (op) {
    case FREYA_OP_AND:
    case FREYA_OP_OR:
        if (left->kind != FREYA_TYPE_BOOL ||
            right->kind != FREYA_TYPE_BOOL) {
            freya_checker_diag(checker, span,
                 "logical operators require bool operands, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_EQ:
    case FREYA_OP_NE:
        if (freya_type_equal(left, right) &&
            (left->kind == FREYA_TYPE_MAP ||
             left->kind == FREYA_TYPE_SET) &&
            left->type_args.count > 0 &&
            (left->kind == FREYA_TYPE_SET ||
             (left->type_args.count == 2 &&
              scalar_equality_type(
                  checker,
                  *(FreyaType **)freya_vec_get(&left->type_args,
                                               1))))) {
            return freya_checker_make_type(checker, FREYA_TYPE_BOOL,
                                           span);
        }
        if (!freya_type_equal(left, right) ||
            !scalar_equality_type(checker, left)) {
            freya_checker_diag(checker, span,
                 "equality requires two values of the same scalar, "
                 "range, or scalar-payload enum type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE:
        if (!freya_type_equal(left, right) ||
            (!freya_kind_is_numeric(left->kind) &&
             left->kind != FREYA_TYPE_STRING &&
             left->kind != FREYA_TYPE_CHAR)) {
            freya_checker_diag(checker, span,
                 "comparison requires two numeric operands of the "
                 "same type or two strings, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_IN:
    case FREYA_OP_NOT_IN:
        if (right->kind == FREYA_TYPE_ARRAY) {
            if (!freya_type_equal(left, right->elem) ||
                !scalar_equality_type(checker, left)) {
                freya_checker_diag(checker, span,
                     "membership in an array requires an element of the "
                     "array element type with scalar equality, found %s "
                     "in %s",
                     freya_type_name(left, left_name, sizeof left_name),
                     freya_type_name(right, right_name, sizeof right_name));
            }
        } else if (right->kind == FREYA_TYPE_STRING) {
            if (left->kind != FREYA_TYPE_STRING &&
                left->kind != FREYA_TYPE_CHAR) {
                freya_checker_diag(checker, span,
                     "membership in a string requires a string "
                     "substring or a char, found %s",
                     freya_type_name(left, left_name, sizeof left_name));
            }
        } else if (right->kind == FREYA_TYPE_MAP ||
                   right->kind == FREYA_TYPE_SET) {
            FreyaType *key = right->type_args.count > 0
                                 ? *(FreyaType **)freya_vec_get(
                                       &right->type_args, 0)
                                 : NULL;
            if (key == NULL || !freya_type_equal(left, key)) {
                freya_checker_diag(
                    checker, span,
                    "membership in a %s requires a %s, found %s",
                    right->kind == FREYA_TYPE_MAP ? "map" : "set",
                    right->kind == FREYA_TYPE_MAP ? "key" : "element",
                    freya_type_name(left, left_name,
                                    sizeof left_name));
            }
        } else if (right->kind == FREYA_TYPE_RANGE) {
            if (left->kind != FREYA_TYPE_INT) {
                freya_checker_diag(checker, span,
                     "membership in a range requires an int, found %s",
                     freya_type_name(left, left_name, sizeof left_name));
            }
        } else {
            freya_checker_diag(checker, span,
                 "membership requires an array, string, range, map, "
                 "or set on the right, found %s",
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return freya_checker_make_type(checker, FREYA_TYPE_BOOL, span);
    case FREYA_OP_BIT_AND:
    case FREYA_OP_BIT_OR:
    case FREYA_OP_BIT_XOR:
        if (!freya_kind_is_integer(left->kind) ||
            !freya_type_equal(left, right)) {
            freya_checker_diag(checker, span,
                 "bitwise operators require two integer operands of "
                 "the same type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_SHL:
    case FREYA_OP_SHR:
        /* The shift count is an int or the shifted type itself. */
        if (!freya_kind_is_integer(left->kind) ||
            (right->kind != FREYA_TYPE_INT &&
             !freya_type_equal(left, right))) {
            freya_checker_diag(checker, span,
                 "shift requires an integer value and an int or "
                 "same-type count, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_ADD:
        if ((left->kind == FREYA_TYPE_STRING ||
             left->kind == FREYA_TYPE_CHAR) &&
            (right->kind == FREYA_TYPE_STRING ||
             right->kind == FREYA_TYPE_CHAR) &&
            (left->kind == FREYA_TYPE_STRING ||
             right->kind == FREYA_TYPE_STRING)) {
            return freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
        }
        /* fall through */
    case FREYA_OP_SUB:
    case FREYA_OP_DIV:
    case FREYA_OP_POW:
    case FREYA_OP_FLOOR_DIV:
        if (!freya_type_equal(left, right) ||
            !freya_kind_is_numeric(left->kind)) {
            freya_checker_diag(checker, span,
                 "arithmetic requires two numeric operands of the "
                 "same type (no implicit conversion), found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_MUL:
        if ((left->kind == FREYA_TYPE_STRING &&
             right->kind == FREYA_TYPE_INT) ||
            (left->kind == FREYA_TYPE_INT &&
             right->kind == FREYA_TYPE_STRING)) {
            return freya_checker_make_type(checker, FREYA_TYPE_STRING, span);
        }
        if (!freya_type_equal(left, right) ||
            !freya_kind_is_numeric(left->kind)) {
            freya_checker_diag(checker, span,
                 "multiplication requires two numeric operands of "
                 "the same type, or a string and an int repeat "
                 "count, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    case FREYA_OP_MOD:
        if (!freya_kind_is_integer(left->kind) ||
            !freya_type_equal(left, right)) {
            freya_checker_diag(checker, span,
                 "%% requires two integer operands of the same "
                 "type, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return freya_checker_error_type(checker, span);
        }
        return left;
    default:
        return freya_checker_error_type(checker, span);
    }
}

static FreyaType *check_binary(FreyaChecker *checker, FreyaExpr *expr) {
    FreyaType *left = freya_checker_check_expr(checker, expr->left, NULL);
    FreyaType *right = freya_checker_check_expr(checker, expr->right, NULL);
    const char *trait_name = NULL;
    const char *method_name = NULL;
    FreyaTraitMethodMatch tmatch;
    /* Operator overloading through the builtin traits. Builtin
       scalar/string/range semantics keep precedence because trait
       dispatch only applies to struct, enum, and abstract
       receivers; an Eq impl on a scalar-payload enum therefore
       wins over builtin enum equality. */
    if ((left->kind == FREYA_TYPE_STRUCT ||
         left->kind == FREYA_TYPE_ENUM ||
         left->kind == FREYA_TYPE_PARAM) &&
        freya_type_equal(left, right) &&
        freya_checker_operator_trait(expr->op, &trait_name,
                                     &method_name) &&
        freya_checker_find_trait_method_in(checker, left, trait_name,
                                           method_name, &tmatch)) {
        freya_checker_annotate_trait_dispatch(checker, expr, &tmatch,
                                              left, method_name);
        if (expr->op == FREYA_OP_EQ || expr->op == FREYA_OP_NE ||
            expr->op == FREYA_OP_LT || expr->op == FREYA_OP_LE ||
            expr->op == FREYA_OP_GT || expr->op == FREYA_OP_GE) {
            return freya_checker_make_type(checker, FREYA_TYPE_BOOL,
                                           expr->span);
        }
        return left;
    }
    return freya_checker_binary_result_type(checker, expr->op, left, right, expr->span);
}


int freya_checker_check_block(FreyaChecker *checker, FreyaVec *body);


/* Whether a field omitted from a constructor takes a defined
   zero value: numeric/bool/char zero, empty string/array/map/set,
   0..0 range, tuple of zeros, struct of zeros, Option None, and
   an enum whose first variant is unit or carries a zero payload.
   dyn, function, Iterator, Result, and bare type parameter fields
   have no zero; the constructor must take a matching parameter.
   Recursive declarations terminate through the seen list: a type
   already being expanded is not zeroable by recursion alone,
   except through Option, which is None without expanding. */
static int type_has_zero(FreyaChecker *checker, const FreyaType *type,
                         const char *const *seen, size_t seen_count) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    switch (type->kind) {
    case FREYA_TYPE_INT:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_CHAR:
    case FREYA_TYPE_BOOL:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_ARRAY:
    case FREYA_TYPE_MAP:
    case FREYA_TYPE_SET:
    case FREYA_TYPE_RANGE:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (!type_has_zero(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i),
                    seen, seen_count)) {
                return 0;
            }
        }
        return 1;
    case FREYA_TYPE_STRUCT: {
        const FreyaStructDecl *decl =
            freya_checker_find_struct(checker, type->struct_name);
        const char *seen_next[32];
        if (decl == NULL || seen_count >= 32) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], decl->name) == 0) {
                return 0;
            }
        }
        for (i = 0; i < seen_count; i++) {
            seen_next[i] = seen[i];
        }
        seen_next[seen_count] = decl->name;
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            FreyaType *field_type = field->type;
            if (decl->type_params.count > 0 &&
                type->type_args.count == decl->type_params.count) {
                field_type = freya_checker_substitute_type(
                    checker, field_type, &decl->type_params,
                    &type->type_args);
            }
            if (!type_has_zero(checker, field_type, seen_next,
                               seen_count + 1)) {
                return 0;
            }
        }
        return 1;
    }
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl =
            freya_checker_find_enum(checker, type->struct_name);
        const FreyaEnumVariant *variant;
        const char *seen_next[32];
        if (decl == NULL || decl->variants.count == 0 ||
            seen_count >= 32) {
            return 0;
        }
        if (strcmp(decl->name, "Option") == 0) {
            return 1;
        }
        if (strcmp(decl->name, "Result") == 0) {
            return 0;
        }
        for (i = 0; i < seen_count; i++) {
            if (strcmp(seen[i], decl->name) == 0) {
                return 0;
            }
        }
        for (i = 0; i < seen_count; i++) {
            seen_next[i] = seen[i];
        }
        seen_next[seen_count] = decl->name;
        variant = (const FreyaEnumVariant *)freya_vec_get(
            &decl->variants, 0);
        if (variant->payload == NULL) {
            return 1;
        }
        {
            FreyaType *payload = variant->payload;
            if (decl->type_params.count > 0 &&
                type->type_args.count == decl->type_params.count) {
                payload = freya_checker_substitute_type(
                    checker, payload, &decl->type_params,
                    &type->type_args);
            }
            return type_has_zero(checker, payload, seen_next,
                                 seen_count + 1);
        }
    }
    default:
        return 0;
    }
}

static FreyaType *check_enum_variant(FreyaChecker *checker, FreyaExpr *expr,
                                     FreyaType *expected) {
    const FreyaStructDecl *class_decl =
        freya_checker_find_struct(checker, expr->resolved_name);
    if (class_decl != NULL) {
        /* Type::name(...) on a struct/class: a static method call
           for classes, diagnosed otherwise. Transforms in place
           to an ordinary call of the lowered Receiver.name
           function, keeping the class type arguments for the
           monomorphizer. */
        FreyaType *receiver;
        FreyaMethodMatch match;
        FreyaVec params;
        const char *internal_name = NULL;
        FreyaExpr *name_expr;
        size_t i;
        if (expr->module_alias != NULL) {
            freya_checker_diag(checker, expr->span,
                               "unknown module '%s'",
                               expr->module_alias);
        }
        if (!class_decl->is_class) {
            freya_checker_diag(
                checker, expr->span,
                "'%s' is a struct, not a class or enum; :: calls "
                "are enum variants or class static methods",
                class_decl->name);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        receiver = freya_checker_make_type(checker, FREYA_TYPE_STRUCT,
                                           expr->span);
        receiver->struct_name = class_decl->name;
        receiver->type_args = expr->type_args;
        if (class_decl->type_params.count == 0 &&
            expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span,
                               "class '%s' is not generic",
                               class_decl->name);
        }
        if (class_decl->type_params.count > 0 &&
            expr->type_args.count != class_decl->type_params.count) {
            freya_checker_diag(
                checker, expr->span,
                "generic class '%s' requires %zu explicit type "
                "argument(s), as in %s<int>::%s(...), found %zu",
                class_decl->name, class_decl->type_params.count,
                class_decl->name, expr->text, expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        freya_checker_check_bounds(checker, &class_decl->type_params,
                                   &expr->type_args, expr->span,
                                   class_decl->name);
        if (!freya_checker_find_method(checker, receiver, expr->text,
                                       &match)) {
            freya_checker_diag(
                checker, expr->span,
                "class '%s' has no static method '%s'",
                class_decl->name, expr->text);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (!match.method->is_static) {
            freya_checker_diag(
                checker, expr->span,
                "method '%s' of class '%s' is not static; call it "
                "on a value, as in value.%s(...)",
                expr->text, class_decl->name, expr->text);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        if (match.method->is_class_member &&
            !freya_checker_member_accessible(checker, class_decl->name,
                                             match.method->is_pub)) {
            freya_checker_diag_private_member(
                checker, expr->span,
                match.method->is_constructor ? "constructor"
                                             : "static method",
                class_decl->name,
                match.method->is_constructor ? "init" : expr->text);
        }
        freya_checker_method_signature(checker, &match, &params,
                                       &internal_name);
        freya_checker_normalize_args(checker, expr, &match.method->params,
                                     0, &class_decl->type_params,
                                     &expr->type_args, "static method",
                                     expr->text);
        name_expr = (FreyaExpr *)freya_arena_alloc(checker->arena,
                                                   sizeof *name_expr);
        memset(name_expr, 0, sizeof *name_expr);
        name_expr->kind = FREYA_EXPR_NAME;
        name_expr->span = expr->span;
        name_expr->text = internal_name;
        freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
        freya_vec_init(&name_expr->fields, sizeof(FreyaFieldInit));
        freya_vec_init(&name_expr->type_args, sizeof(FreyaType *));
        freya_vec_init(&name_expr->arms, sizeof(FreyaMatchArm));
        freya_vec_init(&name_expr->captures, sizeof(FreyaCapture));
        freya_vec_init(&name_expr->arg_names, sizeof(const char *));
        freya_vec_init(&name_expr->interp_parts,
                       sizeof(FreyaInterpPart));
        freya_vec_init(&name_expr->dyn_vtable,
                       sizeof(FreyaDynVtableEntry));
        name_expr->core_method = -1;
        name_expr->variant_index = (size_t)-1;
        expr->kind = FREYA_EXPR_CALL;
        expr->left = name_expr;
        expr->module_alias = NULL;
        expr->resolved_name = internal_name;
        if (class_decl->type_params.count > 0 &&
            expr->type_args.count == class_decl->type_params.count) {
            return freya_checker_substitute_type(
                checker, match.method->return_type,
                &class_decl->type_params, &expr->type_args);
        }
        return match.method->return_type;
    }
    freya_checker_reject_named_args(checker, expr, "an enum variant");
    const FreyaEnumDecl *decl;
    const FreyaEnumVariant *variant = NULL;
    FreyaType *result;
    FreyaType *prechecked_payload = NULL;
    size_t i;
    if (expr->module_alias != NULL) {
        freya_checker_diag(checker, expr->span, "unknown module '%s'",
             expr->module_alias);
    }
    decl = freya_checker_find_enum(checker, expr->resolved_name);
    if (decl == NULL) {
        freya_checker_diag(checker, expr->span, "unknown enum '%s'",
             expr->resolved_name == NULL ? "?" : expr->resolved_name);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    /* Context inference: Some(x)/None against an annotated
       Option<T> takes T from the annotation. Explicit type
       arguments always win and are checked against the context by
       the caller. */
    if (expr->type_args.count == 0 && decl->type_params.count > 0 &&
        expected != NULL && expected->kind == FREYA_TYPE_ENUM &&
        expected->struct_name != NULL &&
        strcmp(expected->struct_name, decl->name) == 0 &&
        expected->type_args.count == decl->type_params.count) {
        for (i = 0; i < expected->type_args.count; i++) {
            FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &expected->type_args, i));
        }
    }
    /* Payload inference for a one-parameter enum whose variant
       payload is exactly that parameter: Some(2) is Option<int>
       even without an annotated context. */
    if (expr->type_args.count == 0 && decl->type_params.count == 1 &&
        expr->args.count == 1) {
        const char *param = *(const char *const *)freya_vec_get(
            &decl->type_params, 0);
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaEnumVariant *candidate =
                (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
            if (strcmp(candidate->name, expr->text) == 0 &&
                candidate->payload != NULL &&
                candidate->payload->kind == FREYA_TYPE_PARAM &&
                candidate->payload->struct_name != NULL &&
                strcmp(candidate->payload->struct_name, param) == 0) {
                FreyaExpr *arg =
                    *(FreyaExpr **)freya_vec_get(&expr->args, 0);
                prechecked_payload =
                    freya_checker_check_expr(checker, arg, NULL);
                FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                               prechecked_payload);
                break;
            }
        }
    }
    if (decl->type_params.count == 0 && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span, "enum '%s' is not generic", decl->name);
    }
    if (decl->type_params.count > 0 &&
        expr->type_args.count != decl->type_params.count) {
        freya_checker_diag(checker, expr->span,
             "generic enum '%s' requires %zu explicit type "
             "argument(s) or an annotated context, found %zu",
             decl->name, decl->type_params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(checker,
                      *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                      "a type argument");
    }
    freya_checker_check_bounds(checker, &decl->type_params,
                               &expr->type_args, expr->span, decl->name);
    for (i = 0; i < decl->variants.count; i++) {
        const FreyaEnumVariant *candidate =
            (const FreyaEnumVariant *)freya_vec_get(&decl->variants, i);
        if (strcmp(candidate->name, expr->text) == 0) {
            variant = candidate;
            expr->variant_index = i;
            break;
        }
    }
    if (variant == NULL) {
        freya_checker_diag(checker, expr->span, "enum '%s' has no variant '%s'",
             decl->name, expr->text);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (variant->payload == NULL) {
        if (expr->args.count != 0) {
            freya_checker_diag(checker, expr->span,
                 "variant '%s' takes no payload, found %zu argument(s)",
                 expr->text, expr->args.count);
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
    } else {
        FreyaType *payload = variant->payload;
        if (decl->type_params.count > 0 &&
            expr->type_args.count == decl->type_params.count) {
            payload = freya_checker_substitute_type(checker, payload,
                                      &decl->type_params,
                                      &expr->type_args);
        }
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span,
                 "variant '%s' takes one payload argument, found %zu",
                 expr->text, expr->args.count);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(checker,
                           *(FreyaExpr **)freya_vec_get(&expr->args, i),
                           NULL);
            }
        } else {
            FreyaExpr *arg =
                *(FreyaExpr **)freya_vec_get(&expr->args, 0);
            FreyaType *actual = prechecked_payload != NULL
                                    ? prechecked_payload
                                    : freya_checker_check_expr(checker, arg,
                                                               payload);
            freya_checker_expect_type(checker, arg->span, payload, actual,
                        "variant payload type mismatch");
        }
    }
    result = freya_checker_make_type(checker, FREYA_TYPE_ENUM, expr->span);
    result->struct_name = decl->name;
    for (i = 0; i < expr->type_args.count; i++) {
        FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                       *(FreyaType **)freya_vec_get(&expr->type_args, i));
    }
    expr->resolved_name = decl->name;
    return result;
}

/* Finds an impl method for a receiver type. A generic impl matches
   a concrete receiver of the same declaration; the caller supplies
   explicit type arguments for impl plus method parameters. */
int freya_checker_find_method(FreyaChecker *checker, const FreyaType *receiver,
                       const char *name, FreyaMethodMatch *out) {
    size_t i;
    size_t j;
    for (i = 0; i < checker->program->impls.count; i++) {
        const FreyaImplDecl *impl = (const FreyaImplDecl *)freya_vec_get(
            &checker->program->impls, i);
        const FreyaType *impl_receiver = impl->receiver;
        int matches = 0;
        if (impl_receiver->kind == receiver->kind &&
            impl_receiver->struct_name != NULL &&
            receiver->struct_name != NULL &&
            strcmp(impl_receiver->struct_name, receiver->struct_name) ==
                0) {
            if (impl->type_params.count == 0) {
                matches = freya_type_equal(impl_receiver, receiver);
            } else {
                matches = impl_receiver->type_args.count ==
                          receiver->type_args.count;
            }
        }
        if (!matches || impl->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < impl->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&impl->methods, j);
            if (strcmp(method->name, name) == 0) {
                out->impl = impl;
                out->method = method;
                return 1;
            }
        }
    }
    return 0;
}

/* Combined impl+method type parameters and the internal function
   name for a method, shared by checker, monomorphizer lowering,
   and iterator resolution. */
void freya_checker_method_signature(FreyaChecker *checker, const FreyaMethodMatch *match,
                             FreyaVec *params_out, const char **name_out) {
    char receiver_name[512];
    char buffer[768];
    freya_vec_init(params_out, sizeof(FreyaTypeParam));
    {
        size_t i;
        for (i = 0; i < match->impl->type_params.count; i++) {
            FREYA_VEC_PUSH(checker->arena, params_out, FreyaTypeParam,
                           *(FreyaTypeParam *)freya_vec_get(
                               &match->impl->type_params, i));
        }
        for (i = 0; i < match->method->type_params.count; i++) {
            FREYA_VEC_PUSH(checker->arena, params_out, FreyaTypeParam,
                           *(FreyaTypeParam *)freya_vec_get(
                               &match->method->type_params, i));
        }
    }
    freya_type_mangled_name(match->impl->receiver, receiver_name,
                            sizeof receiver_name);
    snprintf(buffer, sizeof buffer, "%s.%s", receiver_name,
             match->method->name);
    *name_out = freya_arena_strdup(checker->arena, buffer);
}

FreyaType *freya_checker_check_method_call_receiver(FreyaChecker *checker,
                                             FreyaExpr *expr,
                                             FreyaType *receiver) {
    FreyaMethodMatch match;
    FreyaVec params;
    const char *internal_name = NULL;
    size_t i;
    if (receiver->kind == FREYA_TYPE_ERROR) {
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (receiver->kind == FREYA_TYPE_DYN) {
        FreyaType *dyn_result = NULL;
        if (freya_checker_check_dyn_method_call(checker, expr, receiver,
                                                &dyn_result)) {
            return dyn_result;
        }
        /* Iterator adapters on a dyn Iterator fall through to the
           core method check below. */
        FreyaType *core_result = NULL;
        freya_checker_reject_named_args(checker, expr,
                                        "a core method");
        if (freya_checker_check_core_method(checker, expr, receiver,
                                            &core_result)) {
            return core_result != NULL
                       ? core_result
                       : freya_checker_error_type(checker, expr->span);
        }
        {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span,
                "type %s has no method '%s'; a trait object exposes "
                "only the methods of its trait and supertraits",
                freya_type_name(receiver, name_buffer,
                                sizeof name_buffer),
                expr->text);
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(
                checker,
                *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (!freya_checker_find_method(checker, receiver, expr->text, &match)) {
        FreyaTraitMethodMatch tmatch;
        int ambiguous = 0;
        if (freya_checker_find_trait_method(checker, receiver,
                                            expr->text, &tmatch,
                                            &ambiguous)) {
            if (ambiguous) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "method '%s' is ambiguous for type %s: more than "
                    "one trait provides it",
                    expr->text,
                    freya_type_name(receiver, name_buffer,
                                    sizeof name_buffer));
                for (i = 0; i < expr->args.count; i++) {
                    freya_checker_check_expr(
                        checker,
                        *(FreyaExpr **)freya_vec_get(&expr->args, i),
                        NULL);
                }
                return freya_checker_error_type(checker, expr->span);
            }
            return freya_checker_check_trait_method_call(
                checker, expr, receiver, &tmatch);
        }
        FreyaType *core_result = NULL;
        freya_checker_reject_named_args(checker, expr,
                                        "a core method or function field");
        if (freya_checker_check_core_method(checker, expr, receiver,
                                            &core_result)) {
            return core_result != NULL
                       ? core_result
                       : freya_checker_error_type(checker, expr->span);
        }
        if (receiver->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *decl =
                freya_checker_find_struct(checker, receiver->struct_name);
            size_t field_index;
            if (decl != NULL) {
                for (field_index = 0; field_index < decl->fields.count;
                     field_index++) {
                    const FreyaStructField *field =
                        (const FreyaStructField *)freya_vec_get(
                            &decl->fields, field_index);
                    FreyaType *field_type;
                    if (strcmp(field->name, expr->text) != 0) continue;
                    if (decl->is_class &&
                        !freya_checker_member_accessible(
                            checker, decl->name, field->is_pub)) {
                        freya_checker_diag_private_member(
                            checker, expr->span, "field", decl->name,
                            field->name);
                    }
                    field_type = field->type;
                    if (decl->type_params.count > 0 &&
                        receiver->type_args.count ==
                            decl->type_params.count) {
                        field_type = freya_checker_substitute_type(
                            checker, field_type, &decl->type_params,
                            &receiver->type_args);
                    }
                    if (field_type->kind == FREYA_TYPE_FUNCTION) {
                        expr->is_field_call = 1;
                        if (expr->args.count != field_type->params.count) {
                            freya_checker_diag(
                                checker, expr->span,
                                "function field '%s' expects %zu "
                                "argument(s), found %zu",
                                expr->text, field_type->params.count,
                                expr->args.count);
                        }
                        for (i = 0; i < expr->args.count; i++) {
                            FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(
                                &expr->args, i);
                            FreyaType *expected =
                                i < field_type->params.count
                                    ? *(FreyaType **)freya_vec_get(
                                          &field_type->params, i)
                                    : NULL;
                            FreyaType *actual = freya_checker_check_expr(
                                checker, arg, expected);
                            if (expected != NULL) {
                                freya_checker_expect_type(
                                    checker, arg->span, expected, actual,
                                    "argument type mismatch");
                            }
                        }
                        return field_type->return_type;
                    }
                    break;
                }
            }
        }
        {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span, "type %s has no method '%s'",
                 freya_type_name(receiver, name_buffer,
                                 sizeof name_buffer),
                 expr->text);
        }
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (match.method->is_static) {
        char name_buffer[160];
        freya_checker_diag(
            checker, expr->span,
            "method '%s' is static; call it as %s::%s(...) instead "
            "of on a value",
            expr->text,
            freya_type_name(receiver, name_buffer, sizeof name_buffer),
            expr->text);
        for (i = 0; i < expr->args.count; i++) {
            freya_checker_check_expr(
                checker,
                *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return freya_checker_error_type(checker, expr->span);
    }
    if (match.method->is_property &&
        !match.method->is_property_setter &&
        expr->args.count != 0) {
        freya_checker_diag(
            checker, expr->span,
            "property '%s' is accessed without parentheses, as in "
            "value.%s",
            expr->text, expr->text);
    }
    if (match.method->is_class_member &&
        !freya_checker_member_accessible(checker,
                                         receiver->struct_name,
                                         match.method->is_pub)) {
        freya_checker_diag_private_member(
            checker, expr->span,
            match.method->is_property ? "property" : "method",
            receiver->struct_name,
            match.method->is_property_setter
                ? match.method->name + 5
                : match.method->name);
    }
    freya_checker_method_signature(checker, &match, &params, &internal_name);
    expr->resolved_name = internal_name;
    if (expr->type_args.count == 0 && match.impl->type_params.count > 0 &&
        match.method->type_params.count == 0 &&
        receiver->type_args.count == match.impl->type_params.count) {
        /* The receiver type already fixes the impl parameters, as
           in Box<int>.get(); explicit arguments remain available
           and are required when the method adds its own. */
        size_t k;
        for (k = 0; k < receiver->type_args.count; k++) {
            FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &receiver->type_args, k));
        }
    }
    if (params.count == 0 && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span, "method '%s' is not generic",
             expr->text);
    }
    if (params.count > 0 && expr->type_args.count != params.count) {
        freya_checker_diag(checker, expr->span,
             "generic method '%s' requires %zu explicit type "
             "argument(s) (impl parameters first), found %zu",
             expr->text, params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(checker,
                      *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                      "a type argument");
    }
    freya_checker_check_bounds(checker, &params, &expr->type_args,
                               expr->span, expr->text);
    /* A var self receiver writes back, so the receiver must be a
       mutable variable. */
    if (match.method->params.count > 0) {
        const FreyaParam *self_param =
            (const FreyaParam *)freya_vec_get(&match.method->params, 0);
        if (self_param->is_var) {
            if (expr->left->kind != FREYA_EXPR_NAME) {
                freya_checker_diag(checker, expr->span,
                     "method '%s' takes var self and must be called "
                     "on a mutable variable",
                     expr->text);
            } else {
                const FreyaCheckerSymbol *symbol =
                    freya_checker_lookup_symbol(checker, expr->left->text);
                if (symbol != NULL && !symbol->mutable) {
                    freya_checker_diag(checker, expr->span,
                         "method '%s' takes var self but '%s' is "
                         "immutable; declare it with var",
                         expr->text, expr->left->text);
                }
            }
        }
    }
    freya_checker_normalize_args(checker, expr, &match.method->params, 1,
                                 &params, &expr->type_args, "method",
                                 expr->text);
    if (params.count > 0 && expr->type_args.count == params.count) {
        return freya_checker_substitute_type(checker, match.method->return_type,
                               &params, &expr->type_args);
    }
    return match.method->return_type;
}

static FreyaType *check_method_call(FreyaChecker *checker, FreyaExpr *expr) {
    FreyaType *receiver = freya_checker_check_expr(checker, expr->left, NULL);
    return freya_checker_check_method_call_receiver(checker, expr,
                                                    receiver);
}

static FreyaType *check_expr_inner(FreyaChecker *checker, FreyaExpr *expr,
                                   FreyaType *expected) {
    FreyaType *result;
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        if ((expr->literal_kind == FREYA_TYPE_INT &&
             expr->int_value >= 0 &&
             expr->uint_value > (uint64_t)INT64_MAX) ||
            (expr->literal_kind == FREYA_TYPE_I32 &&
             expr->int_value > INT32_MAX)) {
            freya_checker_diag(
                checker, expr->span,
                "integer literal is too large for its type; the "
                "minimum value is written with a leading '-'");
        }
        result = freya_checker_make_type(
            checker,
            expr->literal_kind == FREYA_TYPE_VOID ? FREYA_TYPE_INT
                                                  : expr->literal_kind,
            expr->span);
        break;
    case FREYA_EXPR_FLOAT:
        result = freya_checker_make_type(
            checker,
            expr->literal_kind == FREYA_TYPE_VOID ? FREYA_TYPE_FLOAT
                                                  : expr->literal_kind,
            expr->span);
        break;
    case FREYA_EXPR_BOOL:
        result = freya_checker_make_type(checker, FREYA_TYPE_BOOL, expr->span);
        break;
    case FREYA_EXPR_STRING:
        result = freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        break;
    case FREYA_EXPR_NAME: {
        const FreyaCheckerSymbol *symbol =
            freya_checker_lookup_symbol(checker, expr->text);
        if (symbol != NULL) {
            result = symbol->type;
        } else if (freya_checker_find_const(checker, expr->text) != NULL) {
            const FreyaConstDecl *decl =
                freya_checker_find_const(checker, expr->text);
            expr->resolved_name = decl->name;
            result = decl->type;
        } else if (freya_checker_find_function(checker, expr->text) != NULL) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            result = freya_checker_check_function_ref(checker, expr);
        } else {
            {
                const char *suggestion =
                    freya_checker_suggest_name(checker, expr->text);
                if (suggestion != NULL) {
                    freya_checker_diag(
                        checker, expr->span,
                        "unknown variable '%s'; did you mean "
                        "'%s'?",
                        expr->text, suggestion);
                } else {
                    freya_checker_diag(checker, expr->span,
                                       "unknown variable '%s'",
                                       expr->text);
                }
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_LAMBDA:
        result = freya_checker_check_lambda(checker, expr);
        break;
    case FREYA_EXPR_AWAIT: {
        FreyaType *operand =
            freya_checker_check_expr(checker, expr->left, NULL);
        if (!checker->in_async) {
            freya_checker_diag(
                checker, expr->span,
                "await outside an async function or async lambda; "
                "declare it with 'async function' (or 'async fn') "
                "returning Future<T>, or drive the future with "
                "std.block_on");
        }
        if (operand->kind == FREYA_TYPE_FUTURE ||
            operand->kind == FREYA_TYPE_TASK) {
            result = operand->elem;
        } else {
            if (operand->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "await requires a Future<T> or Task<T> operand, "
                    "found %s",
                    freya_type_name(operand, name_buffer,
                                    sizeof name_buffer));
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_MACRO_CALL:
        freya_checker_diag(checker, expr->span,
                           "macro invocation was not expanded");
        result = freya_checker_error_type(checker, expr->span);
        break;
    case FREYA_EXPR_UNSAFE: {
        int saved_unsafe = checker->in_unsafe;
        checker->in_unsafe = 1;
        result = freya_checker_check_expr(checker, expr->left, expected);
        checker->in_unsafe = saved_unsafe;
        break;
    }
    case FREYA_EXPR_FUNCTION_REF:
        result = freya_checker_check_function_ref(checker, expr);
        break;
    case FREYA_EXPR_UNARY: {
        FreyaType *operand = freya_checker_check_expr(checker, expr->left, NULL);
        if (expr->op == FREYA_OP_NOT) {
            if (operand->kind != FREYA_TYPE_BOOL &&
                operand->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span, "not requires a bool operand");
            }
            result = freya_checker_make_type(checker, FREYA_TYPE_BOOL, expr->span);
        } else if (expr->op == FREYA_OP_BIT_NOT) {
            if (!freya_kind_is_integer(operand->kind) &&
                operand->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                                   "~ requires an integer operand");
                result = freya_checker_error_type(checker, expr->span);
            } else {
                result = operand;
            }
        } else {
            FreyaTraitMethodMatch tmatch;
            if (expr->op == FREYA_OP_NEG &&
                (operand->kind == FREYA_TYPE_STRUCT ||
                 operand->kind == FREYA_TYPE_ENUM ||
                 operand->kind == FREYA_TYPE_PARAM) &&
                freya_checker_find_trait_method_in(
                    checker, operand, "Neg", "neg", &tmatch)) {
                freya_checker_annotate_trait_dispatch(
                    checker, expr, &tmatch, operand, "neg");
                result = operand;
            } else if ((expr->op == FREYA_OP_NEG &&
                        !freya_kind_is_signed_integer(operand->kind) &&
                        !freya_kind_is_float(operand->kind)) ||
                       (expr->op == FREYA_OP_POS &&
                        !freya_kind_is_numeric(operand->kind))) {
                if (operand->kind != FREYA_TYPE_ERROR) {
                    freya_checker_diag(
                        checker, expr->span,
                        expr->op == FREYA_OP_NEG
                            ? "unary - requires a signed numeric operand "
                              "(int, i32, float, or f32), or a Neg impl "
                              "for a user type; unsigned values have "
                              "no negation"
                            : "unary + requires a numeric operand");
                }
                result = freya_checker_error_type(checker, expr->span);
            } else {
                result = operand;
            }
        }
        break;
    }
    case FREYA_EXPR_BINARY:
        result = check_binary(checker, expr);
        break;
    case FREYA_EXPR_CALL:
        result = check_call(checker, expr, expected);
        break;
    case FREYA_EXPR_INDEX: {
        FreyaType *base = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *index = freya_checker_check_expr(
            checker, expr->right,
            base->kind == FREYA_TYPE_MAP && base->type_args.count == 2
                ? *(FreyaType **)freya_vec_get(&base->type_args, 0)
                : NULL);
        if (base->kind == FREYA_TYPE_MAP &&
            base->type_args.count == 2) {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&base->type_args, 0);
            if (!freya_type_equal(index, key) &&
                index->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                char key_buffer[160];
                freya_checker_diag(
                    checker, expr->right->span,
                    "map index must be %s, found %s",
                    freya_type_name(key, key_buffer,
                                    sizeof key_buffer),
                    freya_type_name(index, name_buffer,
                                    sizeof name_buffer));
            }
            result = *(FreyaType **)freya_vec_get(&base->type_args, 1);
        } else {
            if (index->kind != FREYA_TYPE_INT &&
                index->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->right->span,
                     "index must be int");
            }
            if (base->kind == FREYA_TYPE_ARRAY) {
                result = base->elem;
            } else if (base->kind == FREYA_TYPE_STRING) {
                result = freya_checker_make_type(checker, FREYA_TYPE_CHAR, expr->span);
            } else {
                if (base->kind != FREYA_TYPE_ERROR) {
                    char name_buffer[160];
                    freya_checker_diag(checker, expr->span, "cannot index a value of type %s",
                         freya_type_name(base, name_buffer, sizeof name_buffer));
                }
                result = freya_checker_error_type(checker, expr->span);
            }
        }
        break;
    }
    case FREYA_EXPR_FIELD: {
        FreyaType *base = freya_checker_check_expr(checker, expr->left, NULL);
        result = freya_checker_error_type(checker, expr->span);
        if (base->kind == FREYA_TYPE_TUPLE) {
            if (expr->text != NULL) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "tuple %s has no field '%s'; use a numeric index "
                    "such as .0",
                    freya_type_name(base, name_buffer,
                                    sizeof name_buffer),
                    expr->text);
            } else if (expr->variant_index >= base->params.count) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "tuple index %zu is out of range for %s",
                    expr->variant_index,
                    freya_type_name(base, name_buffer,
                                    sizeof name_buffer));
            } else {
                result = *(FreyaType **)freya_vec_get(
                    &base->params, expr->variant_index);
            }
        } else if (expr->text == NULL &&
                   base->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span,
                "numeric index .%zu requires a tuple, found %s",
                expr->variant_index,
                freya_type_name(base, name_buffer, sizeof name_buffer));
        } else if (base->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *decl =
                freya_checker_find_struct(checker, base->struct_name);
            int found = 0;
            if (decl != NULL) {
                for (i = 0; i < decl->fields.count; i++) {
                    const FreyaStructField *field =
                        (const FreyaStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (strcmp(field->name, expr->text) == 0) {
                        if (decl->is_class &&
                            !freya_checker_member_accessible(
                                checker, decl->name, field->is_pub)) {
                            freya_checker_diag_private_member(
                                checker, expr->span, "field",
                                decl->name, field->name);
                        }
                        result = field->type;
                        if (decl->type_params.count > 0 &&
                            base->type_args.count ==
                                decl->type_params.count) {
                            result = freya_checker_substitute_type(
                                checker, result, &decl->type_params,
                                &base->type_args);
                        }
                        found = 1;
                        break;
                    }
                }
            }
            if (!found && decl != NULL && decl->is_class) {
                /* Property access desugars to the getter method
                   call in place; the receiver type arguments become
                   the method type arguments. */
                FreyaMethodMatch match;
                if (freya_checker_find_method(checker, base, expr->text,
                                              &match) &&
                    match.method->is_property &&
                    !match.method->is_property_setter) {
                    size_t k;
                    expr->kind = FREYA_EXPR_METHOD_CALL;
                    expr->type_args.count = 0;
                    for (k = 0; k < base->type_args.count; k++) {
                        FREYA_VEC_PUSH(
                            checker->arena, &expr->type_args,
                            FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &base->type_args, k));
                    }
                    result = freya_checker_check_method_call_receiver(
                        checker, expr, base);
                    found = 1;
                } else {
                    char setter_name[256];
                    snprintf(setter_name, sizeof setter_name,
                             "$set$%s", expr->text);
                    if (freya_checker_find_method(
                            checker, base, setter_name, &match) &&
                        match.method->is_property_setter) {
                        freya_checker_diag(
                            checker, expr->span,
                            "property '%s' of class '%s' is "
                            "write-only; it declares a setter but "
                            "no getter",
                            expr->text, decl->name);
                        found = 1;
                    }
                }
            }
            if (!found) {
                freya_checker_diag(checker, expr->span, "struct '%s' has no field '%s'",
                     base->struct_name, expr->text);
            }
        } else if (base->kind == FREYA_TYPE_DYN) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span,
                "trait object %s has no field '%s'; only trait "
                "methods are accessible through a dyn value",
                freya_type_name(base, name_buffer, sizeof name_buffer),
                expr->text == NULL ? "?" : expr->text);
        } else if (base->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span,
                 "field access requires a struct, found %s",
                 freya_type_name(base, name_buffer, sizeof name_buffer));
        }
        break;
    }
    case FREYA_EXPR_ARRAY_LITERAL: {
        FreyaType *elem_expected =
            expected != NULL && expected->kind == FREYA_TYPE_ARRAY
                ? expected->elem
                : NULL;
        FreyaType *elem = elem_expected;
        if (expr->args.count == 0 && elem == NULL) {
            freya_checker_diag(checker, expr->span,
                 "cannot infer the element type of an empty array literal; "
                 "annotate the declaration");
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *element =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaType *element_type = freya_checker_check_expr(checker, element, elem);
            if (elem == NULL) {
                elem = element_type;
            } else {
                freya_checker_expect_type(checker, element->span, elem, element_type,
                            "array element type mismatch");
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        result->elem = elem;
        break;
    }
    case FREYA_EXPR_COLLECTION_LITERAL: {
        int is_map = strcmp(expr->text, "Map") == 0;
        FreyaType *type = freya_checker_make_type(
            checker, is_map ? FREYA_TYPE_MAP : FREYA_TYPE_SET,
            expr->span);
        type->struct_name = expr->text;
        type->type_args = expr->type_args;
        freya_checker_validate_type(checker, type, 0,
                                    "a collection literal");
        if (type->type_args.count == (is_map ? 2u : 1u)) {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            FreyaType *value = is_map
                                   ? *(FreyaType **)freya_vec_get(
                                         &type->type_args, 1)
                                   : NULL;
            for (i = 0; i < expr->args.count; i++) {
                FreyaExpr *entry =
                    *(FreyaExpr **)freya_vec_get(&expr->args, i);
                FreyaType *want = is_map && (i % 2 == 1) ? value : key;
                FreyaType *got = freya_checker_check_expr(
                    checker, entry, want);
                freya_checker_expect_type(
                    checker, entry->span, want, got,
                    is_map ? (i % 2 == 1 ? "map value type mismatch"
                                          : "map key type mismatch")
                           : "set element type mismatch");
            }
        } else {
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i),
                    NULL);
            }
        }
        result = type;
        break;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        const FreyaStructDecl *decl = freya_checker_find_struct(checker, expr->text);
        if (decl == NULL) {
            freya_checker_diag(checker, expr->span, "unknown struct '%s'", expr->text);
            for (i = 0; i < expr->fields.count; i++) {
                freya_checker_check_expr(checker,
                           ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))
                               ->value,
                           NULL);
            }
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        if (expr->module_alias != NULL) {
            freya_checker_diag(checker, expr->span, "unknown module '%s'",
                 expr->module_alias);
        }
        if (decl->type_params.count == 0 && expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span, "struct '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            expr->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, expr->span,
                 "generic struct '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &expr->type_args, expr->span,
                                   decl->name);
        if (decl->is_class && !expr->is_constructor_literal &&
            !freya_checker_member_accessible(checker, decl->name, 0)) {
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, i);
                if (!field->is_pub) {
                    freya_checker_diag(
                        checker, expr->span,
                        "class '%s' has private fields and cannot "
                        "be built with a struct literal outside "
                        "the class body; use its constructor, as "
                        "in %s::new(...)",
                        decl->name, decl->name);
                    break;
                }
            }
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            FreyaType *field_type = field->type;
            size_t j;
            int found = 0;
            if (decl->type_params.count > 0 &&
                expr->type_args.count == decl->type_params.count) {
                field_type = freya_checker_substitute_type(checker, field_type,
                                             &decl->type_params,
                                             &expr->type_args);
            }
            for (j = 0; j < expr->fields.count; j++) {
                FreyaFieldInit *init =
                    (FreyaFieldInit *)freya_vec_get(&expr->fields, j);
                if (strcmp(init->name, field->name) == 0) {
                    FreyaType *actual =
                        freya_checker_check_expr(checker, init->value, field_type);
                    freya_checker_expect_type(checker, init->value->span, field_type,
                                actual, "field type mismatch");
                    found = 1;
                }
            }
            if (!found && expr->is_constructor_literal) {
                if (!type_has_zero(checker, field_type, NULL, 0)) {
                    char name_buffer[160];
                    freya_checker_diag(
                        checker, expr->span,
                        "field '%s' of type %s has no zero value; "
                        "the constructor must take a parameter "
                        "named '%s' or assign self.%s in its body "
                        "after taking one",
                        field->name,
                        freya_type_name(field_type, name_buffer,
                                        sizeof name_buffer),
                        field->name, field->name);
                }
            } else if (!found) {
                freya_checker_diag(checker, expr->span,
                     "struct literal is missing field '%s'", field->name);
            }
        }
        for (i = 0; i < expr->fields.count; i++) {
            FreyaFieldInit *init =
                (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
            size_t j;
            int known = 0;
            int duplicate = 0;
            for (j = 0; j < decl->fields.count; j++) {
                if (strcmp(((const FreyaStructField *)freya_vec_get(
                                &decl->fields, j))
                               ->name,
                           init->name) == 0) {
                    known = 1;
                }
            }
            for (j = 0; j < i; j++) {
                if (strcmp(((FreyaFieldInit *)freya_vec_get(&expr->fields,
                                                            j))
                               ->name,
                           init->name) == 0) {
                    duplicate = 1;
                }
            }
            if (!known) {
                freya_checker_diag(checker, init->span, "struct '%s' has no field '%s'",
                     decl->name, init->name);
                freya_checker_check_expr(checker, init->value, NULL);
            }
            if (duplicate) {
                freya_checker_diag(checker, init->span, "field '%s' is set twice",
                     init->name);
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_STRUCT, expr->span);
        result->struct_name = decl->name;
        for (i = 0; i < expr->type_args.count; i++) {
            FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(&expr->type_args,
                                                        i));
        }
        break;
    }
    case FREYA_EXPR_TUPLE: {
        result = freya_checker_make_type(checker, FREYA_TYPE_TUPLE,
                                         expr->span);
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *elem =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaType *elem_expected =
                expected != NULL && expected->kind == FREYA_TYPE_TUPLE &&
                        expected->params.count == expr->args.count
                    ? *(FreyaType **)freya_vec_get(&expected->params, i)
                    : NULL;
            FreyaType *elem_type =
                freya_checker_check_expr(checker, elem, elem_expected);
            FREYA_VEC_PUSH(checker->arena, &result->params, FreyaType *,
                           elem_type);
        }
        break;
    }
    case FREYA_EXPR_TERNARY: {
        FreyaType *condition = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *then_type;
        FreyaType *else_type;
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->left->span,
                 "conditional condition must be bool");
        }
        then_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
            expected);
        else_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 1),
            expected != NULL ? expected : then_type);
        freya_checker_expect_type(checker,
                    (*(FreyaExpr **)freya_vec_get(&expr->args, 1))->span,
                    then_type, else_type,
                    "conditional branch type mismatch");
        result = then_type;
        break;
    }
    case FREYA_EXPR_RANGE: {
        FreyaType *start = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *end = freya_checker_check_expr(checker, expr->right, NULL);
        if ((start->kind != FREYA_TYPE_INT &&
             start->kind != FREYA_TYPE_ERROR) ||
            (end->kind != FREYA_TYPE_INT &&
             end->kind != FREYA_TYPE_ERROR)) {
            freya_checker_diag(checker, expr->span, "range bounds must be int");
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_RANGE, expr->span);
        break;
    }
    case FREYA_EXPR_SLICE: {
        FreyaType *base = freya_checker_check_expr(checker, expr->left, NULL);
        if (expr->has_start) {
            FreyaType *bound = freya_checker_check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                NULL);
            if (bound->kind != FREYA_TYPE_INT &&
                bound->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span, "slice bounds must be int");
            }
        }
        if (expr->has_end) {
            FreyaType *bound = freya_checker_check_expr(checker, expr->right, NULL);
            if (bound->kind != FREYA_TYPE_INT &&
                bound->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span, "slice bounds must be int");
            }
        }
        if (base->kind == FREYA_TYPE_ARRAY ||
            base->kind == FREYA_TYPE_STRING) {
            result = base;
        } else {
            if (base->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(checker, expr->span,
                     "cannot slice a value of type %s",
                     freya_type_name(base, name_buffer,
                                     sizeof name_buffer));
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_ENUM_VARIANT:
        result = check_enum_variant(checker, expr, expected);
        break;
    case FREYA_EXPR_MATCH: {
        FreyaType *scrutinee = freya_checker_check_expr(checker, expr->left, NULL);
        result = freya_checker_check_match_arms(checker, scrutinee, &expr->arms,
                                  expected, 1, expr->span, NULL);
        break;
    }
    case FREYA_EXPR_TRY: {
        FreyaType *operand = freya_checker_check_expr(checker, expr->left, NULL);
        int is_option = (operand->kind == FREYA_TYPE_ENUM ||
                         operand->kind == FREYA_TYPE_STRUCT) &&
                        operand->struct_name != NULL &&
                        strcmp(operand->struct_name, "Option") == 0 &&
                        operand->type_args.count == 1;
        int is_result = (operand->kind == FREYA_TYPE_ENUM ||
                         operand->kind == FREYA_TYPE_STRUCT) &&
                        operand->struct_name != NULL &&
                        strcmp(operand->struct_name, "Result") == 0 &&
                        operand->type_args.count == 2;
        result = freya_checker_error_type(checker, expr->span);
        if (!is_option && !is_result) {
            if (operand->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    "the ? operator requires an Option or Result "
                    "operand, found %s",
                    freya_type_name(operand, name_buffer,
                                    sizeof name_buffer));
            }
            break;
        }
        expr->try_is_result = is_result;
        expr->variant_index = 1; /* None / Err */
        if (checker->return_type == NULL) {
            freya_checker_diag(checker, expr->span,
                               "the ? operator is only valid inside a "
                               "function");
            break;
        }
        {
            FreyaType *returned = checker->return_type;
            int return_option =
                (returned->kind == FREYA_TYPE_ENUM ||
                 returned->kind == FREYA_TYPE_STRUCT) &&
                returned->struct_name != NULL &&
                strcmp(returned->struct_name, "Option") == 0 &&
                returned->type_args.count == 1;
            int return_result =
                (returned->kind == FREYA_TYPE_ENUM ||
                 returned->kind == FREYA_TYPE_STRUCT) &&
                returned->struct_name != NULL &&
                strcmp(returned->struct_name, "Result") == 0 &&
                returned->type_args.count == 2;
            char operand_name[160];
            char return_name[160];
            if (is_option && !return_option) {
                freya_checker_diag(
                    checker, expr->span,
                    "? on %s requires the enclosing function to return "
                    "Option<T>, but '%s' returns %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    checker->function_name == NULL
                        ? "?"
                        : checker->function_name,
                    freya_type_name(returned, return_name,
                                    sizeof return_name));
                break;
            }
            if (is_result && !return_result) {
                freya_checker_diag(
                    checker, expr->span,
                    "? on %s requires the enclosing function to return "
                    "Result<T, E> with the same error type, but '%s' "
                    "returns %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    checker->function_name == NULL
                        ? "?"
                        : checker->function_name,
                    freya_type_name(returned, return_name,
                                    sizeof return_name));
                break;
            }
            if (is_result &&
                !freya_type_equal(
                    *(FreyaType **)freya_vec_get(&operand->type_args, 1),
                    *(FreyaType **)freya_vec_get(&returned->type_args,
                                                 1))) {
                freya_checker_diag(
                    checker, expr->span,
                    "? error type mismatch: operand %s cannot "
                    "propagate from a function returning %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    freya_type_name(returned, return_name,
                                    sizeof return_name));
                break;
            }
            expr->try_return =
                freya_checker_clone_type(checker, returned);
            if (expr->try_return->kind == FREYA_TYPE_STRUCT) {
                expr->try_return->kind = FREYA_TYPE_ENUM;
            }
            result = *(FreyaType **)freya_vec_get(&operand->type_args, 0);
        }
        break;
    }
    case FREYA_EXPR_INTERPOLATE: {
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *inner =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaInterpPart *part = (FreyaInterpPart *)freya_vec_get(
                &expr->interp_parts, i);
            FreyaType *inner_type =
                freya_checker_check_expr(checker, inner, NULL);
            if (!freya_kind_is_numeric(inner_type->kind) &&
                inner_type->kind != FREYA_TYPE_BOOL &&
                inner_type->kind != FREYA_TYPE_STRING &&
                inner_type->kind != FREYA_TYPE_CHAR &&
                inner_type->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, inner->span,
                    "cannot interpolate a value of type %s; only "
                    "numeric, bool, char, and string values "
                    "interpolate",
                    freya_type_name(inner_type, name_buffer,
                                    sizeof name_buffer));
            }
            if (part->format_width > 1000 ||
                part->format_precision > 1000) {
                freya_checker_diag(
                    checker, inner->span,
                    "format width and precision must be at most 1000");
            }
            if (part->format_precision >= 0 &&
                !freya_kind_is_float(inner_type->kind) &&
                inner_type->kind != FREYA_TYPE_STRING &&
                inner_type->kind != FREYA_TYPE_CHAR &&
                inner_type->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(
                    checker, inner->span,
                    "format precision applies to float, f32, string, "
                    "and char values");
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                         expr->span);
        break;
    }
    case FREYA_EXPR_METHOD_CALL:
        if (expr->left != NULL && expr->left->kind == FREYA_EXPR_NAME &&
            strcmp(expr->left->text, "std") == 0 &&
            freya_checker_lookup_symbol(checker, "std") == NULL) {
            /* std.name(args) is the core stdlib namespace. A local
               named std wins; a module imported as std was already
               rewritten to a qualified call by the loader. */
            FreyaExpr *name_expr = (FreyaExpr *)freya_arena_alloc(
                checker->arena, sizeof *name_expr);
            memset(name_expr, 0, sizeof *name_expr);
            name_expr->kind = FREYA_EXPR_NAME;
            name_expr->span = expr->span;
            name_expr->text = expr->text;
            freya_vec_init(&name_expr->args, sizeof(FreyaExpr *));
            freya_vec_init(&name_expr->fields, sizeof(FreyaFieldInit));
            freya_vec_init(&name_expr->type_args, sizeof(FreyaType *));
            freya_vec_init(&name_expr->arms, sizeof(FreyaMatchArm));
            freya_vec_init(&name_expr->captures, sizeof(FreyaCapture));
            freya_vec_init(&name_expr->arg_names, sizeof(const char *));
            freya_vec_init(&name_expr->interp_parts,
                           sizeof(FreyaInterpPart));
            name_expr->core_method = -1;
            name_expr->variant_index = (size_t)-1;
            expr->kind = FREYA_EXPR_CALL;
            expr->module_alias = "std";
            expr->left = name_expr;
            result = freya_checker_check_std_call(checker, expr, expected);
            break;
        }
        result = check_method_call(checker, expr);
        break;
    default:
        result = freya_checker_error_type(checker, expr->span);
        break;
    }
    expr->type = result;
    return result;
}

/* Every checked expression passes the dyn coercion boundary: when
   the expected type is a trait object and the value coerces, the
   expression is wrapped in place. This one boundary covers let
   and var initializers, assignments, returns, call arguments,
   struct fields, array and tuple elements, ternary branches,
   match arms, and enum payloads, because all of them thread an
   expected type through here. */
FreyaType *freya_checker_check_expr(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *expected) {
    FreyaType *result = check_expr_inner(checker, expr, expected);
    result = freya_checker_maybe_coerce_dyn(checker, expr, expected,
                                            result);
    expr->type = result;
    return result;
}

