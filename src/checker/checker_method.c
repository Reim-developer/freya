#include "checker/internal.h"

/* Method resolution and method-call checking. */
int freya_checker_find_method(FreyaChecker *checker, const FreyaType *receiver,
                       const char *name, FreyaMethodMatch *out) {
    size_t i;
    size_t j;
    freya_vec_init(&out->implement_args, sizeof(FreyaType *));
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement = (const FreyaImplementDecl *)freya_vec_get(
            &checker->program->implement_blocks, i);
        const FreyaType *implement_receiver = implement->receiver;
        FreyaVec implement_args;
        int matches = 0;
        freya_vec_init(&implement_args, sizeof(FreyaType *));
        if (implement->trait_name != NULL) {
            continue;
        }
        if (implement_receiver->kind == FREYA_TYPE_ARRAY ||
            implement_receiver->kind == FREYA_TYPE_MAP ||
            implement_receiver->kind == FREYA_TYPE_SET) {
            /* A container receiver is an exact type pattern:
               the bare and SHARED forms are distinct, every
               implement parameter is bound by the pattern,
               and nested forms match exactly. */
            matches = receiver->kind == implement_receiver->kind &&
                      freya_checker_unify_receiver_pattern(
                          checker, implement, receiver,
                          &implement_args);
        } else if (implement_receiver->kind == receiver->kind &&
            implement_receiver->struct_name != NULL &&
            receiver->struct_name != NULL &&
            strcmp(implement_receiver->struct_name, receiver->struct_name) ==
                0) {
            if (implement->type_params.count == 0) {
                matches = freya_type_equal(implement_receiver, receiver);
            } else {
                matches = implement_receiver->type_args.count ==
                          receiver->type_args.count;
                if (matches) {
                    size_t k;
                    for (k = 0; k < receiver->type_args.count; k++) {
                        FREYA_VEC_PUSH(
                            checker->arena, &implement_args,
                            FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &receiver->type_args, k));
                    }
                }
            }
        }
        if (!matches) {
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
                out->implement_args = implement_args;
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
            {
                size_t t;
                for (t = 0; t < expr->type_args.count; t++) {
                    freya_checker_validate_type(
                        checker,
                        *(FreyaType **)freya_vec_get(
                            &expr->type_args, t),
                        0, "a type argument");
                }
            }
            chosen = freya_checker_resolve_overload(
                checker, expr, &overload_candidates, expr->text,
                receiver, 0);
            if (chosen == NULL) {
                return freya_checker_error_type(checker,
                                                expr->span);
            }
            chosen_match.implement = chosen->implement;
            chosen_match.method = chosen->function;
            if (!freya_checker_method_accessible(
                    checker, chosen->implement, chosen->function,
                    receiver->struct_name)) {
                char name_buffer[160];
                freya_checker_diag_private_member(
                    checker, expr->span, "method",
                    receiver->struct_name != NULL
                        ? receiver->struct_name
                        : freya_type_name(receiver, name_buffer,
                                          sizeof name_buffer),
                    expr->text,
                    chosen->function->is_class_member);
            }
            if (chosen->function->params.count > 0) {
                freya_checker_check_receiver_mode(
                    checker, expr,
                    (const FreyaParam *)freya_vec_get(
                        &chosen->function->params, 0),
                    expr->text, 1);
            }
            expr->is_reference_result =
                chosen->function->return_is_reference;
            freya_checker_method_signature(
                checker, &chosen_match, &chosen_params,
                &chosen_name);
            expr->resolved_name = chosen_name;
            expr->type_args = chosen->type_args;
            expr->callee_function = chosen->function;
            freya_checker_annotation_use_site(
                checker, expr->span,
                &chosen->function->annotations, "METHOD",
                expr->text, chosen_name);
            return freya_checker_overload_substituted(
                checker, chosen, chosen->function->return_type);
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
                if (strcmp(expr->text, "convert") == 0 &&
                    freya_checker_is_convert_trait_name(
                        tmatch.trait->name)) {
                    freya_checker_diag_ex(
                        checker, expr->span,
                        FREYA_DIAG_TYPE_INVALID,
                        "ambiguous convert method",
                        "state the target with 'AS', as in "
                        "'value AS Target'",
                        "method 'convert' is ambiguous for type "
                        "%s: it converts to more than one target",
                        freya_type_name(receiver, name_buffer,
                                        sizeof name_buffer));
                } else {
                    freya_checker_diag(
                        checker, expr->span,
                        FREYA_DIAG_TYPE_INVALID,
                        "method '%s' is ambiguous for type %s: "
                        "more than one trait implement provides it",
                        expr->text,
                        freya_type_name(receiver, name_buffer,
                                        sizeof name_buffer));
                }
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
                                "function field '%s' expects %zu argument(s), found %zu",
                                expr->text, field_type->params.count,
                                expr->args.count);
                        }
                        return freya_checker_check_function_value_args(
                            checker, expr, field_type);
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
        char name_buffer[160];
        freya_checker_diag_private_member(
            checker, expr->span,
            match.method->is_property ? "property" : "method",
            receiver->struct_name != NULL
                ? receiver->struct_name
                : freya_type_name(receiver, name_buffer,
                                  sizeof name_buffer),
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
        "METHOD", expr->text, internal_name);
    if (expr->type_args.count == 0 &&
        strcmp(expr->text, "spawn") == 0 &&
        match.method->in_stdlib_module &&
        freya_checker_type_is_task_group(checker, receiver)) {
        /* TaskGroup.spawn(future) takes its element type
           from the future, as spawn_task does: no ordinary
           generic method expresses that surface. The
           explicit form, group.spawn OF T(future), keeps
           the ordinary generic path below. */
        FreyaType *future;
        FreyaType *task;
        freya_checker_reject_named_args(checker, expr,
                                        "TaskGroup spawn");
        if (match.method->params.count > 0) {
            freya_checker_check_receiver_mode(
                checker, expr,
                (const FreyaParam *)freya_vec_get(
                    &match.method->params, 0),
                expr->text, 1);
        }
        if (expr->args.count != 1) {
            freya_checker_diag(checker, expr->span,
                               FREYA_DIAG_ARG_COUNT,
                               "TaskGroup spawn expects 1 "
                               "argument(s), found %zu",
                               expr->args.count);
            for (i = 0; i < expr->args.count; i++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i),
                    NULL);
            }
            return freya_checker_error_type(checker, expr->span);
        }
        future = freya_checker_check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0),
            NULL);
        if (future->kind != FREYA_TYPE_FUTURE) {
            if (future->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span,
                    FREYA_DIAG_CONCURRENCY_ASYNC,
                    "TaskGroup spawn expects a Future OF T, "
                    "found %s",
                    freya_type_name(future, name_buffer,
                                    sizeof name_buffer));
            }
            return freya_checker_error_type(checker, expr->span);
        }
        FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                       future->elem);
        task = freya_checker_make_type(checker, FREYA_TYPE_TASK,
                                      expr->span);
        task->elem = future->elem;
        return task;
    }
    if (expr->type_args.count == 0 && match.implement->type_params.count > 0 &&
        match.method->type_params.count == 0 &&
        match.implement_args.count ==
            match.implement->type_params.count) {
        /* The receiver already fixes the implement parameters, as
           in Box OF integer.get() or a container pattern binding;
           explicit arguments remain available and are required
           when the method adds its own. */
        size_t k;
        for (k = 0; k < match.implement_args.count; k++) {
            FREYA_VEC_PUSH(checker->arena, &expr->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &match.implement_args, k));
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
             "generic method '%s' requires %zu explicit type argument(s) (implement parameters first), found %zu",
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
    if (match.method->params.count > 0) {
        freya_checker_check_receiver_mode(
            checker, expr,
            (const FreyaParam *)freya_vec_get(&match.method->params,
                                              0),
            expr->text, 1);
    }
    expr->is_reference_result = match.method->return_is_reference;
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
