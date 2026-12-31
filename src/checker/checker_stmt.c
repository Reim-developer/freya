#include "checker/internal.h"

/* Statement checking: assignments, control flow, blocks. */

/* Whether a cleanup expression awaits at its own level. An
   await inside a nested anonymous function belongs to that
   function, not to the cleanup. */
static int cleanup_expr_awaits(const FreyaExpr *expr) {
    size_t i;
    if (expr == NULL || expr->kind == FREYA_EXPR_LAMBDA) {
        return 0;
    }
    if (expr->kind == FREYA_EXPR_AWAIT) {
        return 1;
    }
    if (cleanup_expr_awaits(expr->left) ||
        cleanup_expr_awaits(expr->right)) {
        return 1;
    }
    for (i = 0; i < expr->args.count; i++) {
        if (cleanup_expr_awaits(
                *(FreyaExpr **)freya_vec_get(&expr->args, i))) {
            return 1;
        }
    }
    for (i = 0; i < expr->fields.count; i++) {
        FreyaFieldInit *field =
            (FreyaFieldInit *)freya_vec_get(&expr->fields, i);
        if (cleanup_expr_awaits(field->value)) {
            return 1;
        }
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        if (cleanup_expr_awaits(arm->guard) ||
            cleanup_expr_awaits(arm->value)) {
            return 1;
        }
    }
    return 0;
}

/* A FOR iterable naming a place rooted at a name: next
   takes mutable variable self, so the place advances in
   place and must be mutable exactly as a mutable-self
   method receiver must. A named binding is checked by
   the caller, and a temporary or temporary-rooted place
   is owned by the loop, so neither is asked here. */
static void check_for_place_iterator(FreyaChecker *checker,
                                     FreyaExpr *expr) {
    FreyaExpr *root = expr;
    if (expr->kind != FREYA_EXPR_FIELD &&
        expr->kind != FREYA_EXPR_INDEX) {
        return;
    }
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        root = root->left;
        if (root == NULL) {
            return;
        }
    }
    if (root->kind != FREYA_EXPR_NAME) {
        return;
    }
    freya_checker_check_mutable_place(
        checker, expr, expr->span, "next",
        "takes mutable variable self", 0);
}

/* Returns 1 when the block definitely returns on every path. */
static int check_stmt(FreyaChecker *checker, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_VARIABLE: {
        FreyaType *actual;
        if (stmt->bindings.count > 0) {
            FreyaType *expected = NULL;
            int all_named = 1;
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding =
                    (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                if (binding->name == NULL || binding->type == NULL) {
                    all_named = 0;
                } else {
                    freya_checker_validate_type(checker, binding->type, 0,
                                                "a variable");
                }
            }
            if (all_named) {
                expected = freya_checker_make_type(
                    checker, FREYA_TYPE_TUPLE, stmt->span);
                for (i = 0; i < stmt->bindings.count; i++) {
                    FreyaBinding *binding =
                        (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                    FREYA_VEC_PUSH(checker->arena, &expected->params,
                                   FreyaType *, binding->type);
                }
            }
            {
                int any_reference = 0;
                for (i = 0; i < stmt->bindings.count; i++) {
                    FreyaBinding *binding =
                        (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                    if (binding->is_reference) {
                        any_reference = 1;
                    }
                }
                actual = any_reference
                             ? freya_checker_check_reference_expr(
                                   checker, stmt->expr, expected, 0,
                                   "a destructuring reference "
                                   "binding")
                             : freya_checker_check_expr(
                                   checker, stmt->expr, expected);
            }
            if (actual->kind != FREYA_TYPE_TUPLE &&
                actual->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "destructuring requires a tuple value, found %s",
                    freya_type_name(actual, name_buffer,
                                    sizeof name_buffer));
            } else if (actual->kind == FREYA_TYPE_TUPLE &&
                       actual->params.count != stmt->bindings.count) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->span, FREYA_DIAG_TYPE_INVALID,
                    "destructuring %zu binding(s) from a tuple of %zu "
                    "element(s) (%s): arity mismatch",
                    stmt->bindings.count, actual->params.count,
                    freya_type_name(actual, name_buffer,
                                    sizeof name_buffer));
            }
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding =
                    (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                if (binding->name == NULL) {
                    continue;
                }
                if (binding->type == NULL &&
                    actual->kind == FREYA_TYPE_TUPLE &&
                    i < actual->params.count) {
                    binding->type = *(FreyaType **)freya_vec_get(
                        &actual->params, i);
                } else if (actual->kind == FREYA_TYPE_TUPLE &&
                    i < actual->params.count) {
                    freya_checker_expect_type(
                        checker, binding->span, binding->type,
                        *(FreyaType **)freya_vec_get(&actual->params, i),
                        "destructured element type mismatch");
                }
                if (binding->type == NULL) {
                    binding->type = freya_checker_error_type(
                        checker, binding->span);
                }
                if (binding->annotation_missing) {
                    char what[192];
                    char prefix[192];
                    snprintf(what, sizeof what,
                             "destructured binding '%s'",
                             binding->name);
                    snprintf(prefix, sizeof prefix, "%s",
                             binding->name);
                    freya_checker_diag_missing_annotation(
                        checker, binding->span, what, binding->type,
                        prefix, "");
                }
                if (binding->is_reference) {
                    freya_checker_reference_kind_allowed(
                        checker, binding->type, binding->span,
                        "a destructured reference binding");
                }
                freya_checker_declare_symbol_shadow(
                    checker, binding->name, binding->type,
                    binding->is_mutable,
                    binding->is_reference, binding->is_shadow,
                    binding->span,
                    &binding->is_captured, &binding->result_used);
            }
            return 0;
        }
        int recursive = stmt->is_mutable && !stmt->is_reference &&
                        stmt->expr->kind == FREYA_EXPR_LAMBDA &&
                        stmt->declared != NULL;
        if (stmt->declared != NULL) {
            freya_checker_validate_type(checker, stmt->declared, 0, "a variable");
        }
        if (recursive) {
            freya_checker_declare_symbol_shadow(
                checker, stmt->name, stmt->declared, 1, 0,
                stmt->is_shadow, stmt->name_span,
                &stmt->is_captured, &stmt->result_used);
        }
        if (stmt->is_reference && stmt->declared != NULL) {
            freya_checker_reference_kind_allowed(
                checker, stmt->declared, stmt->span,
                "a reference binding");
        }
        actual = stmt->is_reference
                     ? freya_checker_check_reference_expr(
                           checker, stmt->expr, stmt->declared, 0,
                           "a reference binding initializer")
                     : freya_checker_check_expr(checker, stmt->expr,
                                                stmt->declared);
        if (stmt->declared == NULL) {
            stmt->declared = actual;
            if (stmt->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "variable '%s'",
                         stmt->name);
                snprintf(prefix, sizeof prefix, "%s %s %sVARIABLE %s",
                         stmt->is_mutable ? "MUTABLE" : "IMMUTABLE",
                         stmt->is_reference ? "REFERENCE" : "VALUE",
                         stmt->is_shadow ? "SHADOW " : "",
                         stmt->name);
                freya_checker_diag_missing_annotation(
                    checker, stmt->name_span, what, actual, prefix,
                    " = value");
            }
        } else {
            freya_checker_expect_type(checker, stmt->expr->span, stmt->declared, actual,
                        "initializer type mismatch");
        }
        if (!recursive) {
            freya_checker_declare_symbol_shadow(
                checker, stmt->name, stmt->declared,
                stmt->is_mutable, stmt->is_reference,
                stmt->is_shadow, stmt->name_span,
                &stmt->is_captured, &stmt->result_used);
        }
        return 0;
    }
    case FREYA_STMT_ASSIGN: {
        FreyaType *target_type = NULL;
        FreyaType *actual;
        int target_checked = 0;
        /* A direct BIND to SELF.field in a constructor is
           field initialization. The target base is not a read
           of the whole SELF value, and the target field is
           exempt from the definite read check unless the
           assignment is compound, which reads it first. */
        long direct_field =
            checker->constructor != NULL &&
                    stmt->target->kind == FREYA_EXPR_FIELD &&
                    stmt->target->left != NULL &&
                    stmt->target->left->kind == FREYA_EXPR_NAME &&
                    stmt->target->left->text != NULL &&
                    strcmp(stmt->target->left->text, "SELF") == 0 &&
                    freya_checker_is_constructor_self(
                        checker,
                        freya_checker_find_symbol(checker, "SELF"))
                ? freya_checker_constructor_field_index(
                      checker, stmt->target->text)
                : -1;
        int self_target =
            checker->constructor != NULL &&
            stmt->target->kind == FREYA_EXPR_FIELD &&
            stmt->target->left != NULL &&
            stmt->target->left->kind == FREYA_EXPR_NAME &&
            stmt->target->left->text != NULL &&
            strcmp(stmt->target->left->text, "SELF") == 0 &&
            freya_checker_is_constructor_self(
                checker, freya_checker_find_symbol(checker, "SELF"));
        if (stmt->target->kind == FREYA_EXPR_FIELD &&
            stmt->target->text != NULL) {
            /* Field and property assignment share one receiver
               check. A property assignment desugars to the setter
               method call; compound assignment to a property is
               rejected explicitly rather than read-modify-write
               through getter and setter. */
            FreyaType *base;
            if (self_target) {
                checker->constructor->suppress_self_whole++;
            }
            base = freya_checker_check_expr(
                checker, stmt->target->left, NULL);
            if (self_target) {
                checker->constructor->suppress_self_whole--;
            }
            if (base->kind == FREYA_TYPE_STRUCT) {
                const FreyaStructDecl *decl =
                    freya_checker_find_struct(checker,
                                              base->struct_name);
                const FreyaStructField *field = NULL;
                size_t f;
                if (decl != NULL) {
                    for (f = 0; f < decl->fields.count; f++) {
                        const FreyaStructField *candidate =
                            (const FreyaStructField *)freya_vec_get(
                                &decl->fields, f);
                        if (strcmp(candidate->name,
                                   stmt->target->text) == 0) {
                            field = candidate;
                        }
                    }
                }
                if (decl != NULL && field != NULL) {
                    if (!freya_checker_field_accessible(
                            checker, decl, field->is_pub)) {
                        freya_checker_diag_private_member(
                            checker, stmt->target->span, "field",
                            decl->name, field->name, decl->is_class);
                    }
                    if (direct_field >= 0 && !stmt->is_compound) {
                        checker->constructor->exempt_field =
                            direct_field;
                    }
                    target_type =
                        freya_checker_analyze_assignment(checker, stmt);
                    if (checker->constructor != NULL) {
                        checker->constructor->exempt_field = -1;
                    }
                    target_checked = 1;
                } else if (decl != NULL && decl->is_class) {
                    FreyaMethodMatch getter;
                    FreyaMethodMatch setter;
                    char setter_name[256];
                    int has_getter = freya_checker_find_method(
                                         checker, base,
                                         stmt->target->text,
                                         &getter) &&
                                     getter.method->is_property &&
                                     !getter.method->is_property_setter;
                    snprintf(setter_name, sizeof setter_name,
                             "$set$%s", stmt->target->text);
                    {
                        int has_setter = freya_checker_find_method(
                                             checker, base,
                                             setter_name, &setter) &&
                                         setter.method
                                             ->is_property_setter;
                        if (has_getter || has_setter) {
                            if (self_target) {
                                /* A property setter may read
                                   any field, and assigning
                                   through it initializes no
                                   field directly. */
                                freya_checker_constructor_read_self(
                                    checker, stmt->target->span,
                                    freya_checker_find_symbol(
                                        checker, "SELF"));
                            }
                            if (stmt->is_compound) {
                                freya_checker_diag(
                                    checker, stmt->span,
                                        FREYA_DIAG_TYPE_MISMATCH,
                                    "compound assignment to property "
                                    "'%s' is not supported; write "
                                    "the explicit assignment through "
                                    "the getter and setter",
                                    stmt->target->text);
                                freya_checker_check_expr(
                                    checker, stmt->expr, NULL);
                                return 0;
                            }
                            if (!has_setter) {
                                freya_checker_diag(
                                    checker, stmt->span,
                                        FREYA_DIAG_CONSTRUCTOR_FIELDS,
                                    "property '%s' of class '%s' "
                                    "is read-only; it declares a "
                                    "getter but no setter",
                                    stmt->target->text, decl->name);
                                freya_checker_check_expr(
                                    checker, stmt->expr, NULL);
                                return 0;
                            }
                            {
                                FreyaExpr *call = (FreyaExpr *)
                                    freya_arena_alloc(
                                        checker->arena, sizeof *call);
                                size_t k;
                                memset(call, 0, sizeof *call);
                                call->kind = FREYA_EXPR_METHOD_CALL;
                                call->span = stmt->span;
                                call->text = freya_arena_strdup(
                                    checker->arena, setter_name);
                                call->left = stmt->target->left;
                                freya_vec_init(&call->args,
                                               sizeof(FreyaExpr *));
                                freya_vec_init(&call->fields,
                                               sizeof(FreyaFieldInit));
                                freya_vec_init(&call->type_args,
                                               sizeof(FreyaType *));
                                freya_vec_init(&call->arms,
                                               sizeof(FreyaMatchArm));
                                freya_vec_init(&call->captures,
                                               sizeof(FreyaCapture));
                                freya_vec_init(&call->arg_names,
                                               sizeof(const char *));
                                freya_vec_init(&call->interp_parts,
                                               sizeof(FreyaInterpPart));
                                freya_vec_init(
                                    &call->dynamic_vtable,
                                    sizeof(FreyaDynamicVtableEntry));
                                call->core_method = -1;
                                call->variant_index = (size_t)-1;
                                FREYA_VEC_PUSH(checker->arena,
                                               &call->args,
                                               FreyaExpr *,
                                               stmt->expr);
                                FREYA_VEC_PUSH(checker->arena,
                                               &call->arg_names,
                                               const char *, NULL);
                                for (k = 0;
                                     k < base->type_args.count; k++) {
                                    FREYA_VEC_PUSH(
                                        checker->arena,
                                        &call->type_args, FreyaType *,
                                        *(FreyaType **)freya_vec_get(
                                            &base->type_args, k));
                                }
                                stmt->kind = FREYA_STMT_EXPR;
                                stmt->expr = call;
                                stmt->target = NULL;
                                freya_checker_check_method_call_receiver(
                                    checker, call, base);
                                call->type =
                                    freya_checker_make_type(
                                        checker, FREYA_TYPE_VOID,
                                        stmt->span);
                                return 0;
                            }
                        }
                    }
                }
            }
        }
        if (!target_checked) {
            if (direct_field >= 0 && !stmt->is_compound) {
                checker->constructor->exempt_field = direct_field;
            }
            target_type =
                freya_checker_analyze_assignment(checker, stmt);
            if (checker->constructor != NULL) {
                checker->constructor->exempt_field = -1;
            }
        }
        if (stmt->is_compound) {
            /* ++/-- on a float target steps by 1.0. */
            if ((stmt->op == FREYA_OP_ADD || stmt->op == FREYA_OP_SUB) &&
                stmt->expr->kind == FREYA_EXPR_INTEGER &&
                stmt->expr->integer_value == 1 &&
                freya_kind_is_numeric(target_type->kind) &&
                target_type->kind != FREYA_TYPE_INTEGER) {
                if (freya_kind_is_float(target_type->kind)) {
                    stmt->expr->kind = FREYA_EXPR_FLOAT;
                    stmt->expr->float_value = 1.0;
                }
                stmt->expr->literal_kind = target_type->kind;
                stmt->expr->uint_value = 1;
            }
            actual = freya_checker_check_expr(checker, stmt->expr, NULL);
            {
                const char *trait_name = NULL;
                const char *method_name = NULL;
                FreyaTraitMethodMatch tmatch;
                if ((freya_checker_is_trait_receiver_type(
                         target_type) ||
                     target_type->kind == FREYA_TYPE_PARAM) &&
                    freya_type_equal(target_type, actual) &&
                    freya_checker_operator_trait(stmt->op, &trait_name,
                                                 &method_name) &&
                    freya_checker_find_trait_method_in(
                        checker, target_type, trait_name, method_name,
                        &tmatch) &&
                    (tmatch.implement != NULL ||
                     target_type->kind == FREYA_TYPE_PARAM)) {
                    stmt->trait_name = trait_name;
                    if (tmatch.implement != NULL) {
                        char receiver_name[512];
                        char buffer[768];
                        freya_type_mangled_name(tmatch.implement->receiver,
                                                receiver_name,
                                                sizeof receiver_name);
                        snprintf(buffer, sizeof buffer, "%s.%s.%s",
                                 receiver_name, trait_name,
                                 method_name);
                        stmt->resolved_name = freya_arena_strdup(
                            checker->arena, buffer);
                        stmt->type_args.count = 0;
                        {
                            size_t k;
                            for (k = 0;
                                 k < tmatch.implement_args.count;
                                 k++) {
                                FREYA_VEC_PUSH(
                                    checker->arena, &stmt->type_args,
                                    FreyaType *,
                                    *(FreyaType **)freya_vec_get(
                                        &tmatch.implement_args, k));
                            }
                        }
                    }
                } else {
                    FreyaType *combined =
                        freya_checker_binary_result_type(
                            checker, stmt->op, target_type, actual,
                            stmt->span);
                    freya_checker_expect_type(
                        checker, stmt->span, target_type, combined,
                        "compound assignment type mismatch");
                }
            }
        } else if (stmt->is_rebind) {
            /* A mutable reference field rebind may wrap a
               temporary; a mutable reference binding rebind
               must name a place. */
            int field_rebind =
                stmt->target->kind == FREYA_EXPR_FIELD;
            actual = freya_checker_check_reference_expr(
                checker, stmt->expr, target_type, field_rebind,
                "a mutable reference rebind");
        } else {
            actual = freya_checker_check_expr(checker, stmt->expr, target_type);
            freya_checker_expect_type(checker, stmt->expr->span, target_type, actual,
                        "assignment type mismatch");
        }
        if (direct_field >= 0) {
            freya_checker_constructor_assign(checker, stmt,
                                             stmt->target->text);
        }
        return 0;
    }
    case FREYA_STMT_SELECT: {
        size_t defaults = 0;
        int all_return = stmt->select_arms.count > 0;
        unsigned char *select_entry =
            freya_checker_constructor_snapshot(checker);
        unsigned char **select_exits = (unsigned char **)
            freya_arena_alloc(
                checker->arena,
                (stmt->select_arms.count == 0
                     ? 1
                     : stmt->select_arms.count) *
                    sizeof(unsigned char *));
        int *select_returns = (int *)freya_arena_alloc(
            checker->arena,
            (stmt->select_arms.count == 0
                 ? 1
                 : stmt->select_arms.count) *
                sizeof(int));
        if (stmt->select_arms.count == 0) {
            freya_checker_diag_ex(
                checker, stmt->span,
                FREYA_DIAG_CONCURRENCY_SELECT, "select has no cases",
                "write at least one 'case value = "
                "channel.recv():' arm",
                "a select statement needs at least one case");
        }
        if (stmt->select_arms.count > 63) {
            freya_checker_diag(
                checker, stmt->span, FREYA_DIAG_CONCURRENCY_SELECT,
                "a select statement supports at most 63 cases, "
                "found %zu",
                stmt->select_arms.count);
        }
        for (i = 0; i < stmt->select_arms.count; i++) {
            FreyaSelectArm *arm = (FreyaSelectArm *)freya_vec_get(
                &stmt->select_arms, i);
            size_t mark;
            int body_returns;
            arm->binding_type = NULL;
            if (arm->kind == FREYA_SELECT_DEFAULT) {
                defaults++;
                if (defaults > 1) {
                    freya_checker_diag_ex(
                        checker, arm->span,
                        FREYA_DIAG_CONCURRENCY_SELECT,
                        "duplicate default",
                        "keep one 'DEFAULT:' arm",
                        "a select statement has at most one "
                        "default arm");
                }
            } else if (arm->kind == FREYA_SELECT_AFTER) {
                FreyaType *duration = freya_checker_check_expr(
                    checker, arm->value, NULL);
                if (duration->kind != FREYA_TYPE_INTEGER &&
                    duration->kind != FREYA_TYPE_ERROR) {
                    freya_checker_diag(
                        checker, arm->value->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                        "after duration must be integer milliseconds");
                }
            } else {
                FreyaType *channel = freya_checker_check_expr(
                    checker, arm->channel, NULL);
                if (channel->kind != FREYA_TYPE_CHANNEL &&
                    channel->kind != FREYA_TYPE_ERROR) {
                    freya_checker_diag_ex(
                        checker, arm->channel->span,
                        FREYA_DIAG_CONCURRENCY_SELECT, "not a channel",
                        "select cases wait on a Channel OF T "
                        "value",
                        "a select case needs a Channel OF T, "
                        "found a non-channel value");
                } else if (channel->kind == FREYA_TYPE_CHANNEL) {
                    FreyaType *inner = channel->elem;
                    if (arm->kind == FREYA_SELECT_RECV) {
                        FreyaType *option =
                            freya_checker_make_type(
                                checker, FREYA_TYPE_ENUM,
                                arm->span);
                        option->struct_name = "Maybe";
                        FREYA_VEC_PUSH(checker->arena,
                                       &option->type_args,
                                       FreyaType *, inner);
                        arm->binding_type = option;
                    } else {
                        const char *blocked =
                            freya_checker_nontransferable_kind(
                                checker, inner);
                        if (blocked != NULL) {
                            freya_checker_diag(
                                checker, arm->span,
                                FREYA_DIAG_CONCURRENCY_SEND,
                                "a %s value cannot be sent "
                                "between threads; it names "
                                "suspended execution in one "
                                "heap - send data, a closure, "
                                "a channel, or a join handle "
                                "instead",
                                blocked);
                        }
                        if (arm->value != NULL) {
                            FreyaType *actual =
                                freya_checker_check_expr(
                                    checker, arm->value, inner);
                            freya_checker_expect_type(
                                checker, arm->value->span,
                                inner, actual,
                                "select send type mismatch");
                        }
                        arm->binding_type =
                            freya_checker_make_type(
                                checker, FREYA_TYPE_BOOLEAN,
                                arm->span);
                    }
                }
            }
            mark = freya_checker_scope_enter(checker);
            if (arm->binding != NULL &&
                arm->binding_type != NULL) {
                freya_checker_declare_symbol_shadow(
                    checker, arm->binding, arm->binding_type,
                    arm->binding_is_mutable,
                    arm->binding_is_reference,
                    arm->binding_is_shadow, arm->binding_span,
                    &arm->binding_is_captured, NULL);
            }
            freya_checker_constructor_restore(checker,
                                              select_entry);
            body_returns =
                freya_checker_check_block(checker, &arm->body);
            select_exits[i] =
                freya_checker_constructor_snapshot(checker);
            select_returns[i] = body_returns;
            freya_checker_scope_leave(checker, mark);
            if (!body_returns) {
                all_return = 0;
            }
        }
        freya_checker_constructor_merge(
            checker, select_entry, select_exits, select_returns,
            stmt->select_arms.count, defaults == 0);
        return all_return;
    }
    case FREYA_STMT_MATCH: {
        FreyaType *scrutinee = freya_checker_check_expr(checker, stmt->expr, NULL);
        int all_return = 0;
        freya_checker_check_match_arms(checker, stmt->expr, scrutinee,
                                       &stmt->arms, NULL, 0,
                         stmt->span, &all_return);
        return all_return;
    }
    case FREYA_STMT_DEFER: {
        /* The cleanup lambda captures like a written lambda;
           its result is discarded at scope exit. Inside an
           asynchronous function a cleanup that awaits is an
           asynchronous cleanup: the VM drives its future at
           scope exit, so DEFER AWAIT task and DEFER AWAIT
           group.join() consume at exit. Outside one, AWAIT
           in a cleanup keeps the ordinary diagnostic. */
        FreyaFunction *cleanup = stmt->expr == NULL
                                     ? NULL
                                     : stmt->expr->lambda;
        if (checker->in_async && cleanup != NULL &&
            cleanup->body.count == 1 &&
            cleanup_expr_awaits(
                (*(FreyaStmt **)freya_vec_get(&cleanup->body, 0))
                    ->expr)) {
            FreyaType *future = freya_checker_make_type(
                checker, FREYA_TYPE_FUTURE, stmt->span);
            future->elem = freya_checker_make_type(
                checker, FREYA_TYPE_VOID, stmt->span);
            cleanup->is_async = 1;
            cleanup->return_type = future;
        }
        freya_checker_check_expr(checker, stmt->expr, NULL);
        return 0;
    }
    case FREYA_STMT_USING: {
        FreyaType *actual;
        size_t mark;
        int body_returns;
        if (stmt->declared != NULL) {
            freya_checker_validate_type(checker, stmt->declared, 0,
                                        "a resource");
        }
        actual = stmt->is_reference
                     ? freya_checker_check_reference_expr(
                           checker, stmt->expr, stmt->declared, 0,
                           "a reference resource binding")
                     : freya_checker_check_expr(checker, stmt->expr,
                                                stmt->declared);
        if (stmt->declared == NULL) {
            stmt->declared = actual;
            if (stmt->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "resource '%s'",
                         stmt->name);
                snprintf(prefix, sizeof prefix, "USING %s",
                         stmt->name);
                freya_checker_diag_missing_annotation(
                    checker, stmt->name_span, what, actual, prefix,
                    " = value:");
            }
        } else {
            freya_checker_expect_type(checker, stmt->expr->span,
                                      stmt->declared, actual,
                                      "resource type mismatch");
        }
        mark = freya_checker_scope_enter(checker);
        freya_checker_declare_symbol_shadow(
            checker, stmt->name, stmt->declared, stmt->is_mutable,
            stmt->is_reference,
            stmt->is_shadow, stmt->name_span,
            &stmt->is_captured, NULL);
        /* Checking the synthesized close lambda here gives a
           missing close method an ordinary diagnostic at the
           using statement. */
        freya_checker_check_expr(checker, stmt->target, NULL);
        body_returns =
            freya_checker_check_block(checker, &stmt->body);
        freya_checker_scope_leave(checker, mark);
        return body_returns;
    }
    case FREYA_STMT_EXPR: {
        FreyaType *discarded =
            freya_checker_check_expr(checker, stmt->expr, NULL);
        /* A discarded Result gets the must-use error below;
           the must_use() warning would only duplicate it. */
        if (!(stmt->expr->kind != FREYA_EXPR_OTHERWISE &&
              freya_checker_type_is_result(discarded))) {
            freya_checker_annotation_discarded(checker, stmt->expr);
        }
        /* Must-use: a Result discarded by an expression
           statement is a compile error. The statement form of
           'otherwise error' discards the Success value
           explicitly, and match consumes the Result, so both
           stay legal. Maybe is not must-use. */
        if (stmt->expr->kind != FREYA_EXPR_OTHERWISE &&
            freya_checker_type_is_result(discarded)) {
            char name_buffer[160];
            freya_checker_diag_ex(
                checker, stmt->expr->span, FREYA_DIAG_TYPE_MUST_USE,
                "discarded Result value",
                "handle it with 'OTHERWISE ERROR', match, or "
                "value_or, bind it and match it later, or "
                "return or pass it on",
                "this %s value is discarded; a Result value "
                "must be handled",
                freya_type_name(discarded, name_buffer,
                                sizeof name_buffer));
        }
        /* exit and panic diverge: the path never falls through. */
        return stmt->expr->kind == FREYA_EXPR_CALL &&
               (stmt->expr->std_id == FREYA_STD_EXIT ||
                (stmt->expr->left != NULL &&
                 stmt->expr->left->kind == FREYA_EXPR_NAME &&
                 stmt->expr->left->text != NULL &&
                 strcmp(stmt->expr->left->text, "panic") == 0 &&
                 stmt->expr->module_alias == NULL));
    }
    case FREYA_STMT_IF: {
        int all_return = 1;
        int has_else = 0;
        unsigned char *if_entry =
            freya_checker_constructor_snapshot(checker);
        unsigned char **if_exits = (unsigned char **)
            freya_arena_alloc(
                checker->arena,
                (stmt->branches.count == 0
                     ? 1
                     : stmt->branches.count) *
                    sizeof(unsigned char *));
        int *if_returns = (int *)freya_arena_alloc(
            checker->arena,
            (stmt->branches.count == 0 ? 1
                                       : stmt->branches.count) *
                sizeof(int));
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaBranch *branch =
                (FreyaBranch *)freya_vec_get(&stmt->branches, i);
            size_t mark;
            int branch_returns;
            freya_checker_constructor_restore(checker, if_entry);
            if (branch->condition != NULL) {
                FreyaType *condition =
                    freya_checker_check_expr(checker, branch->condition, NULL);
                if (condition->kind != FREYA_TYPE_BOOLEAN &&
                    condition->kind != FREYA_TYPE_ERROR) {
                    freya_checker_diag(checker, branch->condition->span,
                        FREYA_DIAG_TYPE_MISMATCH,
                         "if condition must be boolean");
                }
            } else {
                has_else = 1;
            }
            mark = freya_checker_scope_enter(checker);
            branch_returns = freya_checker_check_block(checker, &branch->body);
            if_exits[i] =
                freya_checker_constructor_snapshot(checker);
            if_returns[i] = branch_returns;
            freya_checker_scope_leave(checker, mark);
            if (!branch_returns) {
                all_return = 0;
            }
        }
        freya_checker_constructor_merge(
            checker, if_entry, if_exits, if_returns,
            stmt->branches.count, !has_else);
        return has_else && all_return;
    }
    case FREYA_STMT_WHILE: {
        unsigned char *while_entry =
            freya_checker_constructor_snapshot(checker);
        FreyaType *condition = freya_checker_check_expr(checker, stmt->expr, NULL);
        size_t mark;
        if (condition->kind != FREYA_TYPE_BOOLEAN &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, stmt->expr->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "while condition must be boolean");
        }
        freya_checker_constructor_restore(checker, while_entry);
        mark = freya_checker_scope_enter(checker);
        checker->loop_depth++;
        freya_checker_check_block(checker, &stmt->body);
        checker->loop_depth--;
        freya_checker_constructor_loop_exit(checker, while_entry);
        freya_checker_scope_leave(checker, mark);
        return 0;
    }
    case FREYA_STMT_FOR: {
        unsigned char *for_entry =
            freya_checker_constructor_snapshot(checker);
        FreyaType *iterable;
        FreyaType *elem = NULL;
        size_t mark;
        if (stmt->declared != NULL) {
            freya_checker_validate_type(checker, stmt->declared, 0, "a loop variable");
        }
        iterable = freya_checker_check_expr(checker, stmt->expr, NULL);
        stmt->iterable_kind = FREYA_ITERABLE_NONE;
        /* A container with an exact-form Iterator implement
           iterates through that implement: next() supplies
           the loop values, and the loop variable type is the
           implement Item. Builtin container iteration is
           the fallback when no exact-form implement exists,
           so a bare implement never captures a SHARED loop
           and the reverse. */
        {
            FreyaTraitMethodMatch probe;
            int has_container_iterator =
                (iterable->kind == FREYA_TYPE_ARRAY ||
                 iterable->kind == FREYA_TYPE_MAP ||
                 iterable->kind == FREYA_TYPE_SET) &&
                freya_checker_find_trait_method_in(
                    checker, iterable, "Iterator", "next",
                    &probe);
            if (has_container_iterator) {
                stmt->iterable_kind = FREYA_ITERABLE_USER;
            }
        }
        if (iterable->kind == FREYA_TYPE_ARRAY &&
            stmt->iterable_kind != FREYA_ITERABLE_USER) {
            stmt->iterable_kind = FREYA_ITERABLE_ARRAY;
            elem = iterable->elem;
        } else if (iterable->kind == FREYA_TYPE_STRING) {
            stmt->iterable_kind = FREYA_ITERABLE_STRING;
            elem = freya_checker_make_type(checker, FREYA_TYPE_CHARACTER, stmt->span);
        } else if (iterable->kind == FREYA_TYPE_MAP &&
                   iterable->type_args.count == 2 &&
                   stmt->iterable_kind != FREYA_ITERABLE_USER) {
            FreyaType *tuple = freya_checker_make_type(
                checker, FREYA_TYPE_TUPLE, stmt->span);
            stmt->iterable_kind = FREYA_ITERABLE_ARRAY;
            FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &iterable->type_args, 0));
            FREYA_VEC_PUSH(checker->arena, &tuple->params, FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &iterable->type_args, 1));
            elem = tuple;
        } else if (iterable->kind == FREYA_TYPE_SET &&
                   iterable->type_args.count == 1 &&
                   stmt->iterable_kind != FREYA_ITERABLE_USER) {
            stmt->iterable_kind = FREYA_ITERABLE_ARRAY;
            elem = *(FreyaType **)freya_vec_get(&iterable->type_args,
                                                0);
        } else if (iterable->kind == FREYA_TYPE_RANGE) {
            stmt->iterable_kind = FREYA_ITERABLE_RANGE;
            elem = freya_checker_make_type(checker, FREYA_TYPE_INTEGER, stmt->span);
        } else if (iterable->kind == FREYA_TYPE_ITERATOR) {
            stmt->iterable_kind = FREYA_ITERABLE_ADAPTER;
            elem = iterable->elem;
        } else if (iterable->kind == FREYA_TYPE_DYNAMIC &&
                   freya_checker_dynamic_iterator_elem(
                       checker, iterable, &elem, &stmt->dynamic_slot)) {
            stmt->iterable_kind = FREYA_ITERABLE_DYNAMIC;
            if (stmt->expr->kind == FREYA_EXPR_NAME) {
                const FreyaCheckerSymbol *symbol =
                    freya_checker_lookup_symbol(checker,
                                                stmt->expr->text,
                                                stmt->expr->span);
                if (symbol != NULL && !symbol->mutable &&
                        !symbol->is_reference) {
                    freya_checker_diag_immutable(
                        checker, stmt->expr->span, stmt->expr->text,
                        "iterator '%s' is immutable but its next "
                        "method takes mutable variable self",
                        stmt->expr->text);
                }
            }
            check_for_place_iterator(checker, stmt->expr);
        } else if (stmt->iterable_kind == FREYA_ITERABLE_USER ||
                   iterable->kind == FREYA_TYPE_STRUCT ||
                   iterable->kind == FREYA_TYPE_ENUM ||
                   iterable->kind == FREYA_TYPE_PARAM) {
            FreyaTraitMethodMatch tmatch;
            if (!freya_checker_find_trait_method_in(
                    checker, iterable, "Iterator", "next", &tmatch)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->expr->span, FREYA_DIAG_TYPE_BOUND,
                    "type %s is not iterable: it has no implement of "
                    "trait Iterator OF Item%s",
                    freya_type_name(iterable, name_buffer,
                                    sizeof name_buffer),
                    iterable->kind == FREYA_TYPE_PARAM
                        ? "; add an Iterator OF Item bound"
                        : "");
            } else {
                stmt->iterable_kind = FREYA_ITERABLE_USER;
                stmt->trait_name = "Iterator";
                if (tmatch.trait_args.count == 1) {
                    elem = *(FreyaType **)freya_vec_get(
                        &tmatch.trait_args, 0);
                }
                if (tmatch.implement != NULL) {
                    char receiver_name[512];
                    char buffer[768];
                    freya_type_mangled_name(tmatch.implement->receiver,
                                            receiver_name,
                                            sizeof receiver_name);
                    snprintf(buffer, sizeof buffer,
                             "%s.Iterator.next", receiver_name);
                    stmt->resolved_name =
                        freya_arena_strdup(checker->arena, buffer);
                    stmt->type_args.count = 0;
                    {
                        size_t k;
                        for (k = 0;
                             k < tmatch.implement_args.count; k++) {
                            FREYA_VEC_PUSH(
                                checker->arena, &stmt->type_args,
                                FreyaType *,
                                *(FreyaType **)freya_vec_get(
                                    &tmatch.implement_args, k));
                        }
                        if (tmatch.implement->type_params.count > 0) {
                            freya_checker_check_bounds(
                                checker,
                                &tmatch.implement->type_params,
                                &stmt->type_args, stmt->expr->span,
                                receiver_name);
                        }
                    }
                }
                /* next takes mutable variable self: a named iterator must be
                   mutable so it advances in place, a place
                   iterator must name a mutable place so the
                   advance writes back into it, and a
                   temporary is owned by the loop. */
                check_for_place_iterator(checker, stmt->expr);
                if (stmt->expr->kind == FREYA_EXPR_NAME) {
                    const FreyaCheckerSymbol *symbol =
                        freya_checker_lookup_symbol(checker,
                                                    stmt->expr->text,
                                                    stmt->expr->span);
                    if (symbol != NULL && !symbol->mutable) {
                        freya_checker_diag_immutable(
                            checker, stmt->expr->span,
                            stmt->expr->text,
                            "iterator '%s' is immutable but its next "
                            "method takes mutable variable self",
                            stmt->expr->text);
                    }
                }
            }
        } else if (iterable->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, stmt->expr->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "for loop requires an array, string, range, "
                 "Iterator OF T, or iterator value, found %s",
                 freya_type_name(iterable, name_buffer,
                                 sizeof name_buffer));
        }
        if (stmt->declared == NULL) {
            stmt->declared = elem != NULL
                                 ? elem
                                 : freya_checker_error_type(
                                       checker, stmt->span);
            if (stmt->annotation_missing) {
                char what[192];
                char prefix[224];
                snprintf(what, sizeof what, "loop variable '%s'",
                         stmt->name);
                snprintf(prefix, sizeof prefix, "FOR %s %s %s%s",
                         stmt->is_mutable ? "MUTABLE" : "IMMUTABLE",
                         stmt->is_reference ? "REFERENCE" : "VALUE",
                         stmt->is_shadow ? "SHADOW " : "",
                         stmt->name);
                freya_checker_diag_missing_annotation(
                    checker, stmt->name_span, what, elem, prefix,
                    " IN iterable:");
            }
        } else if (elem != NULL) {
            freya_checker_expect_type(checker, stmt->declared->span, elem,
                        stmt->declared, "loop variable type mismatch");
        }
        if (stmt->is_reference) {
            if ((iterable->kind != FREYA_TYPE_ARRAY ||
                 stmt->iterable_kind == FREYA_ITERABLE_USER) &&
                iterable->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "for reference requires an array of element "
                    "places, found %s; strings, ranges, maps, "
                    "sets, and iterators yield values, not places",
                    freya_type_name(iterable, name_buffer,
                                    sizeof name_buffer));
            }
            freya_checker_reference_kind_allowed(
                checker, stmt->declared, stmt->span,
                "a reference loop variable");
            if (iterable->kind == FREYA_TYPE_ARRAY &&
                stmt->iterable_kind == FREYA_ITERABLE_ARRAY &&
                (stmt->expr->kind == FREYA_EXPR_NAME ||
                 stmt->expr->kind == FREYA_EXPR_FIELD ||
                 stmt->expr->kind == FREYA_EXPR_INDEX)) {
                /* The loop variable aliases element places of the
                   iterable place itself, so the iterable compiles
                   as a reference to that place: copy-on-write then
                   clones into the place, not into a hidden copy. */
                stmt->expr->is_reference_context = 1;
            }
        }
        freya_checker_constructor_restore(checker, for_entry);
        mark = freya_checker_scope_enter(checker);
        freya_checker_declare_symbol_shadow(
            checker, stmt->name, stmt->declared, stmt->is_mutable,
            stmt->is_reference, stmt->is_shadow, stmt->name_span,
            &stmt->is_captured, NULL);
        checker->loop_depth++;
        freya_checker_check_block(checker, &stmt->body);
        checker->loop_depth--;
        freya_checker_constructor_loop_exit(checker, for_entry);
        freya_checker_scope_leave(checker, mark);
        return 0;
    }
    case FREYA_STMT_BREAK:
        if (checker->loop_depth == 0) {
            freya_checker_diag(checker, stmt->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION, "break outside a loop");
        }
        return 0;
    case FREYA_STMT_CONTINUE:
        if (checker->loop_depth == 0) {
            freya_checker_diag(checker, stmt->span,
                               FREYA_DIAG_PARSE_INVALID_DECLARATION,
                               "continue outside a loop");
        }
        return 0;
    case FREYA_STMT_DO_NOTHING:
        return 0;
    case FREYA_STMT_YIELD:
        if (checker->yield_type == NULL) {
            freya_checker_diag(
                checker, stmt->span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "yield outside a generator function or generator anonymous "
                "function; declare it with 'GENERATOR FUNCTION' (or "
                "'GENERATOR ANONYMOUS FUNCTION') returning Iterator OF T");
            freya_checker_check_expr(checker, stmt->expr, NULL);
        } else {
            FreyaType *actual = freya_checker_check_expr(
                checker, stmt->expr, checker->yield_type);
            freya_checker_expect_type(checker, stmt->expr->span,
                                      checker->yield_type, actual,
                                      "yield type mismatch");
        }
        return 0;
    case FREYA_STMT_RETURN:
        if (checker->current_is_constructor) {
            /* The synthesized epilogue returns self; a written
               return would either duplicate it or replace the
               constructed value. Bare return is also rejected so
               the body reads as initialization only. The
               synthesized return is checked with the flag cleared
               by check_function_body marking: see below. */
            freya_checker_diag(
                checker, stmt->span, FREYA_DIAG_CONSTRUCTOR_INVALID,
                "a constructor body must not return; it initializes "
                "self, which is returned implicitly");
            if (stmt->expr != NULL) {
                freya_checker_check_expr(checker, stmt->expr, NULL);
            }
            return 1;
        }
        if (checker->yield_type != NULL) {
            /* Generator: bare return ends iteration; a value is
               produced with yield, never returned. */
            if (stmt->expr != NULL) {
                freya_checker_diag(
                    checker, stmt->span, FREYA_DIAG_CONCURRENCY_SEND,
                    "a generator cannot return a value; use 'yield "
                    "value'to produce elements AND bare'return' to "
                    "end iteration");
                freya_checker_check_expr(checker, stmt->expr, NULL);
            }
            return 1;
        }
        if (checker->return_type->kind == FREYA_TYPE_VOID) {
            if (stmt->expr != NULL) {
                freya_checker_diag(checker, stmt->span,
                    FREYA_DIAG_CONCURRENCY_SEND,
                     "function '%s' returns void and cannot return a value",
                     checker->function_name);
                freya_checker_check_expr(checker, stmt->expr, NULL);
            }
        } else {
            if (stmt->expr == NULL) {
                char name_buffer[160];
                freya_checker_diag(checker, stmt->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "function '%s' must return a value of type %s",
                     checker->function_name,
                     freya_type_name(checker->return_type, name_buffer,
                                     sizeof name_buffer));
            } else if (checker->return_is_reference) {
                freya_checker_check_reference_expr(
                    checker, stmt->expr, checker->return_type, 0,
                    "a reference return");
            } else {
                FreyaType *actual =
                    freya_checker_check_expr(checker, stmt->expr, checker->return_type);
                freya_checker_expect_type(checker, stmt->expr->span, checker->return_type,
                            actual, "return type mismatch");
            }
        }
        return 1;
    }
    return 0;
}

int freya_checker_check_block(FreyaChecker *checker, FreyaVec *body) {
    int definitely_returns = 0;
    size_t i;
    if (checker->ast_depth >= FREYA_MAX_AST_DEPTH + 3) {
        if (!checker->ast_depth_reported && body->count > 0) {
            FreyaStmt *stmt =
                *(FreyaStmt **)freya_vec_get(body, 0);
            checker->ast_depth_reported = 1;
            freya_checker_diag(checker, stmt->span,
                               FREYA_DIAG_PARSE_TOO_DEEP,
                               "block is nested too deeply");
        }
        return 0;
    }
    checker->ast_depth++;
    for (i = 0; i < body->count; i++) {
        FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(body, i);
        if (check_stmt(checker, stmt)) {
            definitely_returns = 1;
        }
    }
    checker->ast_depth--;
    return definitely_returns;
}

