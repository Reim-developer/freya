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

FreyaType *freya_checker_check_call(FreyaChecker *checker, FreyaExpr *expr,
                             FreyaType *expected) {
    const char *name = expr->left->text;
    size_t i;
    if (expr->module_alias != NULL &&
        strcmp(expr->module_alias, "builtin") == 0) {
        return freya_checker_check_std_call(checker, expr, expected);
    }
    if (expr->module_alias == NULL &&
        freya_checker_is_plain_builtin(name) &&
        freya_checker_lookup_symbol(checker, name) == NULL &&
        freya_checker_find_function(checker, name) == NULL) {
        expr->module_alias = "builtin";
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
            const char *suggestion =
                freya_checker_suggest_name(checker, name);
            if (suggestion != NULL) {
                char help[192];
                snprintf(help, sizeof help, "did you mean '%s'?",
                         suggestion);
                freya_checker_diag_ex(
                    checker, expr->span, "not found in this scope",
                    help,
                    "unknown function '%s'; did you mean '%s'?",
                    name, suggestion);
            } else {
                freya_checker_diag_ex(
                    checker, expr->span, "not found in this scope",
                    NULL, "unknown function '%s'", name);
            }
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
        if (function->is_unsafe && !checker->in_unsafe) {
            char display[192];
            const char *shown =
                display_qualified_name(display, sizeof display, name);
            freya_checker_diag(
                checker, expr->span,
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
                checker, expr->span,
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
        return function->return_type;
    }
}

