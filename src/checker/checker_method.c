#include "checker/internal.h"

/* Method resolution and method-call checking. */
int freya_checker_find_method(FreyaChecker *checker, const FreyaType *receiver,
                       const char *name, FreyaMethodMatch *out) {
    size_t i;
    size_t j;
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement = (const FreyaImplementDecl *)freya_vec_get(
            &checker->program->implement_blocks, i);
        const FreyaType *implement_receiver = implement->receiver;
        int matches = 0;
        if (implement_receiver->kind == receiver->kind &&
            implement_receiver->struct_name != NULL &&
            receiver->struct_name != NULL &&
            strcmp(implement_receiver->struct_name, receiver->struct_name) ==
                0) {
            if (implement->type_params.count == 0) {
                matches = freya_type_equal(implement_receiver, receiver);
            } else {
                matches = implement_receiver->type_args.count ==
                          receiver->type_args.count;
            }
        }
        if (!matches || implement->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&implement->methods, j);
            if (strcmp(method->name, name) == 0 ||
                (method->overload_name != NULL &&
                 strcmp(method->overload_name, name) == 0)) {
                out->implement = implement;
                out->method = method;
                return 1;
            }
        }
    }
    return 0;
}

/* Combined implement+method type parameters and the internal function
   name for a method, shared by checker, monomorphizer lowering,
   and iterator resolution. */
void freya_checker_method_signature(FreyaChecker *checker, const FreyaMethodMatch *match,
                             FreyaVec *params_out, const char **name_out) {
    char receiver_name[512];
    char buffer[768];
    freya_vec_init(params_out, sizeof(FreyaTypeParam));
    {
        size_t i;
        for (i = 0; i < match->implement->type_params.count; i++) {
            FREYA_VEC_PUSH(checker->arena, params_out, FreyaTypeParam,
                           *(FreyaTypeParam *)freya_vec_get(
                               &match->implement->type_params, i));
        }
        for (i = 0; i < match->method->type_params.count; i++) {
            FREYA_VEC_PUSH(checker->arena, params_out, FreyaTypeParam,
                           *(FreyaTypeParam *)freya_vec_get(
                               &match->method->type_params, i));
        }
    }
    freya_type_mangled_name(match->implement->receiver, receiver_name,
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
    if (receiver->kind == FREYA_TYPE_DYNAMIC) {
        FreyaType *dynamic_result = NULL;
        if (freya_checker_check_dynamic_method_call(checker, expr, receiver,
                                                &dynamic_result)) {
            return dynamic_result;
        }
        /* Iterator adapters on a dynamic Iterator fall through to the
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
                checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_MEMBER,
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
    {
        FreyaVec overload_candidates;
        if (freya_checker_method_overload_candidates(
                checker, receiver, expr->text, 0,
                &overload_candidates) > 0) {
            const FreyaOverloadCandidate *chosen;
            FreyaMethodMatch chosen_match;
            FreyaVec chosen_params;
            const char *chosen_name = NULL;
            if (expr->type_args.count > 0) {
                freya_checker_diag(
                    checker, expr->span,
                    FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                    "overload set '%s' is not generic; remove "
                    "the type arguments",
                    expr->text);
            }
            chosen = freya_checker_resolve_overload(
                checker, expr, &overload_candidates, expr->text);
            if (chosen == NULL) {
                return freya_checker_error_type(checker,
                                                expr->span);
            }
            chosen_match.implement = chosen->implement;
            chosen_match.method = chosen->function;
            if (!freya_checker_method_accessible(
                    checker, chosen->implement, chosen->function,
                    receiver->struct_name)) {
                freya_checker_diag_private_member(
                    checker, expr->span, "method",
                    receiver->struct_name, expr->text,
                    chosen->function->is_class_member);
            }
            if (chosen->function->params.count > 0) {
                const FreyaParam *self_param =
                    (const FreyaParam *)freya_vec_get(
                        &chosen->function->params, 0);
                if (self_param->is_mutable) {
                    if (expr->left->kind != FREYA_EXPR_NAME) {
                        freya_checker_diag(
                            checker, expr->span,
                            FREYA_DIAG_MUTABILITY_RECEIVER,
                            "method '%s' takes mutable variable self "
                            "and must be called on a mutable "
                            "variable",
                            expr->text);
                    } else {
                        const FreyaCheckerSymbol *symbol =
                            freya_checker_lookup_symbol(
                                checker, expr->left->text,
                                expr->left->span);
                        if (symbol != NULL && !symbol->mutable) {
                            freya_checker_diag_immutable(
                                checker, expr->span,
                                expr->left->text,
                                "method '%s' takes mutable variable "
                                "self but '%s' is immutable",
                                expr->text, expr->left->text);
                        }
                    }
                }
            }
            freya_checker_method_signature(
                checker, &chosen_match, &chosen_params,
                &chosen_name);
            expr->resolved_name = chosen_name;
            expr->callee_function = chosen->function;
            freya_checker_annotation_use_site(
                checker, expr->span,
                &chosen->function->annotations, "method",
                expr->text, chosen_name);
            return chosen->function->return_type;
        }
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
                    checker, expr->span, FREYA_DIAG_TYPE_INVALID,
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
                    if (!freya_checker_field_accessible(
                            checker, decl, field->is_pub)) {
                        freya_checker_diag_private_member(
                            checker, expr->span, "field", decl->name,
                            field->name, decl->is_class);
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
                                checker, expr->span, FREYA_DIAG_ARG_COUNT,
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
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_NAME_UNKNOWN_MEMBER, "type %s has no method '%s'",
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
            checker, expr->span, FREYA_DIAG_CONSTRUCTOR_INVALID,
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
            checker, expr->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
            "property '%s' is accessed without parentheses, as in "
            "value.%s",
            expr->text, expr->text);
    }
    if (!freya_checker_method_accessible(checker, match.implement,
                                         match.method,
                                         receiver->struct_name)) {
        freya_checker_diag_private_member(
            checker, expr->span,
            match.method->is_property ? "property" : "method",
            receiver->struct_name,
            match.method->is_property_setter
                ? match.method->name + 5
                : match.method->name,
            match.method->is_class_member);
    }
    freya_checker_method_signature(checker, &match, &params, &internal_name);
    expr->resolved_name = internal_name;
    expr->callee_function = match.method;
    freya_checker_annotation_use_site(
        checker, expr->span, &match.method->annotations,
        "method", expr->text, internal_name);
    if (expr->type_args.count == 0 && match.implement->type_params.count > 0 &&
        match.method->type_params.count == 0 &&
        receiver->type_args.count == match.implement->type_params.count) {
        /* The receiver type already fixes the implement parameters, as
           in Box<integer>.get(); explicit arguments remain available
           and are required when the method adds its own. */
        size_t k;
        for (k = 0; k < receiver->type_args.count; k++) {
            FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &receiver->type_args, k));
        }
    }
    if (params.count == 0 && expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span,
            FREYA_DIAG_TYPE_ARGUMENT_COUNT, "method '%s' is not generic",
             expr->text);
    }
    if (params.count > 0 && expr->type_args.count != params.count) {
        freya_checker_diag(checker, expr->span,
             FREYA_DIAG_TYPE_ARGUMENT_COUNT,
             "generic method '%s' requires %zu explicit type "
             "argument(s) (implement parameters first), found %zu",
             expr->text, params.count, expr->type_args.count);
    }
    for (i = 0; i < expr->type_args.count; i++) {
        freya_checker_validate_type(checker,
                      *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                      "a type argument");
    }
    if (expr->type_args.count == params.count) {
        freya_checker_check_bounds(checker, &params,
                                   &expr->type_args, expr->span,
                                   expr->text);
    }
    /* A mutable variable self receiver writes back, so the receiver must be a
       mutable variable. */
    if (match.method->params.count > 0) {
        const FreyaParam *self_param =
            (const FreyaParam *)freya_vec_get(&match.method->params, 0);
        if (self_param->is_mutable) {
            if (expr->left->kind != FREYA_EXPR_NAME) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_MUTABILITY_RECEIVER,
                     "method '%s' takes mutable variable self and must be called "
                     "on a mutable variable",
                     expr->text);
            } else {
                const FreyaCheckerSymbol *symbol =
                    freya_checker_lookup_symbol(checker, expr->left->text,
                                                expr->left->span);
                if (symbol != NULL && !symbol->mutable) {
                    freya_checker_diag_immutable(
                        checker, expr->span, expr->left->text,
                        "method '%s' takes mutable variable self but '%s' "
                        "is immutable",
                        expr->text, expr->left->text);
                }
            }
        }
    }
    freya_checker_normalize_args(checker, expr, &match.method->params, 1,
                                 &params, &expr->type_args, "method",
                                 expr->text, 0);
    if (params.count > 0 && expr->type_args.count == params.count) {
        return freya_checker_substitute_type(checker, match.method->return_type,
                               &params, &expr->type_args);
    }
    if (params.count > 0) {
        return freya_checker_error_type(checker, expr->span);
    }
    return match.method->return_type;
}



FreyaType *freya_checker_check_method_call(FreyaChecker *checker,
                                           FreyaExpr *expr) {
    FreyaType *receiver =
        freya_checker_check_expr(checker, expr->left, NULL);
    return freya_checker_check_method_call_receiver(checker, expr,
                                                    receiver);
}
