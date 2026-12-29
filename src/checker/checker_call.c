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
/* std::asynchronous spawn_task and block_on_task: the element
   type comes from the future or task argument, block_on_task
   accepts a Future OF T or a Task OF T, and driving the loop
   inside an asynchronous function is rejected. No ordinary
   generic Freya function expresses that surface (a generic
   call writes its type arguments explicitly and takes one
   parameter type), so a call that resolves to the standard
   library declaration lowers to the hidden primitive here.
   Identity is the resolved declaration itself: a standard
   library function named spawn_task or block_on_task defined
   in asynchronous.frey. A user declaration with either name,
   imported or not, is an ordinary function. The explicit
   generic form, spawn_task OF T(future), keeps the ordinary
   generic path through the wrapper declaration. */
static const char *task_primitive_name(const FreyaFunction *function) {
    const char *member;
    const char *file;
    size_t file_length;
    if (function == NULL || !function->in_stdlib_module ||
        function->name == NULL || function->file == NULL) {
        return NULL;
    }
    member = strrchr(function->name, '.');
    member = member == NULL ? function->name : member + 1;
    file = function->file;
    file_length = strlen(file);
    if (file_length < strlen("asynchronous.frey") ||
        strcmp(file + file_length - strlen("asynchronous.frey"),
               "asynchronous.frey") != 0) {
        return NULL;
    }
    if (strcmp(member, "spawn_task") == 0) {
        return "asynchronous_spawn_task";
    }
    if (strcmp(member, "block_on_task") == 0) {
        return "asynchronous_block_on_task";
    }
    return NULL;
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
   strings, characters, ranges, and arrays, tuples, enums, structs,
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
        type->kind == FREYA_TYPE_BOOLEAN ||
        type->kind == FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_CHARACTER || type->kind == FREYA_TYPE_PTR ||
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
    if (expr->module_alias == NULL && name != NULL &&
        strcmp(name, "channel") == 0 &&
        freya_checker_find_symbol(checker, name) == NULL &&
        freya_checker_find_function(checker, name) == NULL) {
        freya_checker_diag_ex(
            checker, expr->span, FREYA_DIAG_PARSE_REMOVED_SPELLING,
            "channel is not a function",
            "construct a channel with 'NEW Channel OF T(capacity: "
            "unbounded)' or a written capacity",
            "'channel' is not a callable function");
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
       type: a local integer named like a function is not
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
        if (expr->args.count != callee->params.count) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "FUNCTION value expects %zu argument(s), found %zu",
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
            arg_type->kind != FREYA_TYPE_BOOLEAN &&
            arg_type->kind != FREYA_TYPE_STRING &&
            arg_type->kind != FREYA_TYPE_CHARACTER &&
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
            return freya_checker_make_type(checker, FREYA_TYPE_INTEGER, expr->span);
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
        return freya_checker_make_type(checker, FREYA_TYPE_INTEGER, expr->span);
    }
    if (strcmp(name, "panic") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_ARG_COUNT,
                 "panic expects 1 argument, found %zu",
                 expr->args.count);
            return expected != NULL
                       ? expected
                       : freya_checker_make_type(checker,
                                                 FREYA_TYPE_VOID,
                                                 expr->span);
        }
        arg_type = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (arg_type->kind == FREYA_TYPE_VOID) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "panic expects a value carrying the failure, "
                 "found void");
        }
        /* Panic never returns, so it fits any expected type:
           a match arm can panic where a value is required. */
        return expected != NULL
                   ? expected
                   : freya_checker_make_type(checker, FREYA_TYPE_VOID,
                                             expr->span);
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
        if (condition->kind != FREYA_TYPE_BOOLEAN &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "assert condition must be boolean");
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
        if (condition->kind != FREYA_TYPE_BOOLEAN &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "%s condition must be boolean", name);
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
        const FreyaFunction *function =
            freya_checker_find_function(checker, name);
        const char *primitive = task_primitive_name(function);
        if (primitive != NULL && expr->type_args.count > 0 &&
            checker->in_async &&
            strcmp(primitive, "asynchronous_block_on_task") == 0) {
            /* The explicit generic form keeps the ordinary
               generic path below; the in-async ban still
               applies to it. */
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                "block_on_task inside an asynchronous function "
                "would deadlock the event loop; await the future "
                "instead");
        }
        if (primitive != NULL && expr->type_args.count == 0) {
            FreyaType *result;
            expr->module_alias = "builtin";
            expr->left->text = primitive;
            checker->in_task_primitive_call = 1;
            result = freya_checker_check_std_call(checker, expr,
                                                 expected);
            checker->in_task_primitive_call = 0;
            return result;
        }
    }
    {
        FreyaVec overload_candidates;
        if (freya_checker_overload_candidates(
                checker, name, &overload_candidates) > 0) {
            const FreyaOverloadCandidate *chosen;
            const FreyaFunction *function;
            size_t t;
            for (t = 0; t < expr->type_args.count; t++) {
                freya_checker_validate_type(
                    checker,
                    *(FreyaType **)freya_vec_get(&expr->type_args,
                                                 t),
                    0, "a type argument");
            }
            chosen = freya_checker_resolve_overload(
                checker, expr, &overload_candidates, name, NULL, 0);
            if (chosen == NULL) {
                return freya_checker_error_type(checker,
                                                expr->span);
            }
            function = chosen->function;
            expr->callee_function = function;
            expr->is_reference_result =
                function->return_is_reference;
            expr->left->text = function->name;
            expr->resolved_name = function->name;
            freya_checker_annotation_use_site(
                checker, expr->span, &function->annotations,
                "FUNCTION", name, function->name);
            if ((function->is_unsafe || function->is_foreign) &&
                !checker->in_unsafe) {
                char display[192];
                const char *shown = display_qualified_name(
                    display, sizeof display, name);
                freya_checker_diag(
                    checker, expr->span,
                    FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                    "call to unsafe function '%s' is outside "
                    "an unsafe expression; write UNSAFE "
                    "%s(...) at the unsafe boundary",
                    shown, shown);
            }
            return freya_checker_overload_substituted(
                checker, chosen, function->return_type);
        }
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
        expr->is_reference_result = function->return_is_reference;
        freya_checker_annotation_use_site(
            checker, expr->span, &function->annotations,
            "FUNCTION", name, function->name);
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
                 "generic function '%s' requires %zu explicit type argument(s), found %zu",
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
        if (function->is_unsafe && !checker->in_unsafe) {
            char display[192];
            const char *shown =
                display_qualified_name(display, sizeof display, name);
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "call to unsafe function '%s' is outside an unsafe "
                "expression; write UNSAFE %s(...) at the unsafe "
                "boundary",
                shown, shown);
        }
        if (function->is_foreign && !checker->in_unsafe) {
            char display[192];
            const char *shown =
                display_qualified_name(display, sizeof display, name);
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_FFI_UNSAFE_REQUIRED,
                "call to foreign function '%s' is outside an unsafe "
                "expression; write UNSAFE %s(...) at the FFI "
                "boundary",
                shown, shown);
        }
        if (function->is_foreign_variadic) {
            /* Fixed parameters check against their declared
               types; the variadic tail accepts scalar C types
               with default promotions (f32 promotes to double
               at the boundary). Named arguments have no C
               meaning here. */
            size_t fixed = function->params.count;
            size_t integer_count = 0;
            size_t float_count = 0;
            freya_checker_reject_named_args(checker, expr,
                                            "an foreign function");
            if (expr->args.count < fixed) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_ARG_COUNT,
                    "foreign function '%s' expects at least %zu "
                    "argument(s), found %zu",
                    name, fixed, expr->args.count);
            }
            if (expr->args.count > 8) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_FFI_SIGNATURE,
                    "variadic foreign call to '%s' has %zu "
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
                            "integer, i32, u32, u64, float, f32, "
                            "boolean, character, string, or pointer",
                            name,
                            freya_type_name(actual, name_buffer,
                                            sizeof name_buffer));
                    }
                }
                if (actual->kind == FREYA_TYPE_FLOAT ||
                    actual->kind == FREYA_TYPE_F32) {
                    float_count++;
                } else {
                    integer_count++;
                }
            }
            if (integer_count > 12 || float_count > 8) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_FFI_SIGNATURE,
                    "foreign call to '%s' has %zu integer-class "
                    "and %zu float-class arguments; the FFI "
                    "supports at most 12 integer-class "
                    "and 8 float-class",
                    name, integer_count, float_count);
            }
        } else {
            freya_checker_normalize_args(checker, expr,
                                         &function->params, 0,
                                         &function->type_params,
                                         &expr->type_args,
                                         "function", name,
                                         function->is_foreign);
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count == function->type_params.count) {
            /* The instantiation must itself be well-formed:
               Callback OF F with a concrete F, hashable map keys,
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
            if (function->return_is_reference) {
                freya_checker_reference_kind_allowed(
                    checker, result, expr->span,
                    "a reference return");
            }
            return result;
        }
        if (function->type_params.count > 0) {
            return freya_checker_error_type(checker, expr->span);
        }
        return function->return_type;
    }
}

