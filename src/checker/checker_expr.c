#include "checker/internal.h"

/* Expression checking dispatch. Binary operators live in
   checker_binary.c, construction in checker_construct.c,
   calls in checker_call.c, methods in checker_method.c, and
   statements in checker_stmt.c. */

/* Records a chosen Convert match on an AS expression: the
   pattern lowered name and implement arguments for a
   concrete receiver, trait dispatch alone for an abstract
   receiver the monomorphizer resolves later. */
static void annotate_convert_match(FreyaChecker *checker,
                                   FreyaExpr *expr,
                                   const FreyaTraitMethodMatch *match,
                                   FreyaType *source) {
    expr->callee_function =
        match->implement_method != NULL ? match->implement_method
                                        : match->method;
    freya_checker_annotation_use_site(
        checker, expr->span, &expr->callee_function->annotations,
        "METHOD", "convert", NULL);
    if (match->implement_method != NULL) {
        freya_checker_annotation_use_site(
            checker, expr->span, &match->method->annotations,
            "METHOD", "convert", NULL);
    }
    freya_checker_annotate_trait_dispatch(checker, expr, match,
                                          source, "convert");
    expr->convert_method = expr->resolved_name;
}

static FreyaType *check_expr_inner(FreyaChecker *checker, FreyaExpr *expr,
                                   FreyaType *expected) {
    FreyaType *result;
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INTEGER:
        if ((expr->literal_kind == FREYA_TYPE_INTEGER &&
             expr->integer_value >= 0 &&
             expr->uint_value > (uint64_t)INT64_MAX) ||
            (expr->literal_kind == FREYA_TYPE_I32 &&
             expr->integer_value > INT32_MAX)) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                "integer literal is too large for its type; the "
                "minimum value is written with a leading '-'");
        }
        result = freya_checker_make_type(
            checker,
            expr->literal_kind == FREYA_TYPE_VOID ? FREYA_TYPE_INTEGER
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
    case FREYA_EXPR_BOOLEAN:
        result = freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN, expr->span);
        break;
    case FREYA_EXPR_STRING:
        result = freya_checker_make_type(checker, FREYA_TYPE_STRING, expr->span);
        break;
    case FREYA_EXPR_NAME: {
        const FreyaCheckerSymbol *symbol =
            freya_checker_lookup_symbol(checker, expr->text, expr->span);
        freya_checker_constructor_read_self(checker, expr->span,
                                            symbol);
        if (symbol != NULL) {
            if (symbol->result_used_flag != NULL) {
                *symbol->result_used_flag = 1;
            }
            result = symbol->type;
        } else if (freya_checker_find_constant(checker, expr->text) != NULL) {
            const FreyaConstantDecl *decl =
                freya_checker_find_constant(checker, expr->text);
            expr->resolved_name = decl->name;
            freya_checker_annotation_use_site(
                checker, expr->span, &decl->annotations,
                "CONSTANT", expr->text, decl->name);
            result = decl->type;
        } else if (freya_checker_find_function(checker, expr->text) != NULL) {
            expr->kind = FREYA_EXPR_FUNCTION_REF;
            result = freya_checker_check_function_ref(
                checker, expr, expected);
        } else {
            {
                const char *suggestion =
                    freya_checker_suggest_name(checker, expr->text);
                if (suggestion != NULL) {
                    char help[192];
                    snprintf(help, sizeof help,
                             "did you mean '%s'?", suggestion);
                    freya_checker_diag_ex(
                        checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_VARIABLE,
                        "not found in this scope", help,
                        "unknown variable '%s'", expr->text);
                } else {
                    freya_checker_diag_ex(
                        checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_VARIABLE,
                        "not found in this scope", NULL,
                        "unknown variable '%s'", expr->text);
                }
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_LAMBDA:
        result = freya_checker_check_lambda(checker, expr, expected);
        break;
    case FREYA_EXPR_AWAIT: {
        FreyaType *operand =
            freya_checker_check_expr(checker, expr->left, NULL);
        if (!checker->in_async) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                "await outside an asynchronous function or asynchronous anonymous function; "
                "declare it with 'ASYNCHRONOUS FUNCTION' (or 'ASYNCHRONOUS ANONYMOUS FUNCTION') "
                "returning Future OF T, or drive the future with "
                "block_on_task");
        }
        if (operand->kind == FREYA_TYPE_FUTURE ||
            operand->kind == FREYA_TYPE_TASK) {
            result = operand->elem;
        } else {
            if (operand->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_CONCURRENCY_ASYNC,
                    "await requires a Future OF T or Task OF T operand, "
                    "found %s",
                    freya_type_name(operand, name_buffer,
                                    sizeof name_buffer));
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_CONVERT: {
        /* source AS TargetType: the one conversion form. A
           primitive conversion is numeric to numeric or
           integer to character and back, range-checked at
           runtime. A SHARED DYNAMIC target is the explicit
           trait-object conversion: boxing a concrete or
           bounded value, upcasting a subtrait object, or
           wrapping an iterable as a dynamic Iterator; it is
           checker-recognized, so a user Convert implement
           cannot hijack it. A custom conversion is an
           IMPLEMENT Convert OF Target FOR Source block whose
           convert method runs. Anything else is an error
           naming both types; there is no implicit conversion
           anywhere else in the language. */
        FreyaType *target = expr->convert_type;
        FreyaType *source_expected = NULL;
        if (expr->left->kind == FREYA_EXPR_ARRAY_LITERAL &&
            target->kind == FREYA_TYPE_ARRAY) {
            /* An array literal converted with AS takes its
               element type from the target, so an empty literal
               needs no separate annotation:
               ARRAY END AS SHARED ARRAY OF Node. */
            source_expected =
                freya_checker_clone_type(checker, target);
            source_expected->is_shared = 0;
        }
        if (expr->left->kind == FREYA_EXPR_ARRAY_LITERAL &&
            expr->left->args.count == 0 &&
            target->kind == FREYA_TYPE_DYNAMIC &&
            target->struct_name != NULL &&
            strcmp(target->struct_name, "Iterator") == 0 &&
            target->type_args.count == 1) {
            /* An array literal converted to a dynamic Iterator
               takes its element type from the target, so an
               empty literal needs no separate annotation:
               ARRAY END AS SHARED DYNAMIC Iterator OF integer. */
            source_expected = freya_checker_make_type(
                checker, FREYA_TYPE_ARRAY, expr->span);
            source_expected->elem = *(FreyaType **)freya_vec_get(
                &target->type_args, 0);
        }
        FreyaType *source = freya_checker_check_expr(
            checker, expr->left, source_expected);
        freya_checker_validate_type(checker, target, 0, "conversion target");
        if (source->kind == FREYA_TYPE_ERROR ||
            target->kind == FREYA_TYPE_ERROR) {
            result = target;
            break;
        }
        if (freya_type_equal(source, target)) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                "conversion from %s to itself is redundant; "
                "bind the value directly without 'AS'",
                freya_type_name(source, name_buffer,
                                sizeof name_buffer));
            result = target;
            break;
        }
        if (target->kind == FREYA_TYPE_DYNAMIC) {
            /* The explicit trait-object conversion. The operand
               node is wrapped in place into the conversion node
               and this node becomes it, so the compiler, the
               monomorphizer, and the JIT see the same node an
               expected-type context used to insert. A failed
               conversion leaves this node a plain conversion
               with the target type, so checking continues
               without a cascade; it never compiles. */
            FreyaExpr *operand = expr->left;
            result = freya_checker_convert_dynamic_as(
                checker, operand, target, source);
            if (operand->kind == FREYA_EXPR_DYNAMIC_COERCE) {
                *expr = *operand;
                expr->span = operand->span;
            } else {
                expr->convert_method = NULL;
                expr->trait_name = NULL;
            }
            break;
        }
        if ((source->kind == FREYA_TYPE_ARRAY ||
             source->kind == FREYA_TYPE_MAP ||
             source->kind == FREYA_TYPE_SET) &&
            source->kind == target->kind &&
            source->is_shared != target->is_shared) {
            /* The explicit form conversion: AS SHARED wraps a
               cloned spine in the shared shell, AS bare clones
               the spine out of it. The element shape must match
               exactly; only the form changes. */
            FreyaType *shape =
                freya_checker_clone_type(checker, source);
            shape->is_shared = target->is_shared;
            shape->binding_is_mutable =
                target->binding_is_mutable;
            shape->binding_is_reference =
                target->binding_is_reference;
            if (freya_type_equal(shape, target)) {
                expr->convert_method = NULL;
                expr->trait_name = NULL;
                expr->core_method = target->is_shared
                                        ? FREYA_CORE_CONTAINER_SHARE
                                        : FREYA_CORE_CONTAINER_CLONE;
                result = target;
                break;
            }
        }
        if ((freya_kind_is_numeric(source->kind) &&
             freya_kind_is_numeric(target->kind)) ||
            (source->kind == FREYA_TYPE_CHARACTER &&
             target->kind == FREYA_TYPE_INTEGER) ||
            (source->kind == FREYA_TYPE_INTEGER &&
             target->kind == FREYA_TYPE_CHARACTER)) {
            expr->convert_method = NULL;
            result = target;
            break;
        }
        {
            /* The convert method of a Convert trait whose
               substituted trait argument is the target. The
               implement lookup pattern-matches a generic
               receiver (Box OF T for Box OF integer) and
               substitutes the trait argument (T becomes
               integer); an abstract source matches through
               its Convert bound and a dynamic source through
               its vtable. A candidate whose implement bounds
               fail is remembered so the diagnostic names the
               bound instead of claiming no conversion. */
            size_t trait_index;
            int found = 0;
            int ambiguous = 0;
            int bound_failed = 0;
            FreyaTraitMethodMatch chosen_match;
            FreyaTraitMethodMatch failed_match;
            FreyaVec wanted_args;
            expr->convert_method = NULL;
            expr->trait_name = NULL;
            expr->resolved_name = NULL;
            expr->type_args.count = 0;
            memset(&chosen_match, 0, sizeof chosen_match);
            memset(&failed_match, 0, sizeof failed_match);
            freya_vec_init(&wanted_args, sizeof(FreyaType *));
            FREYA_VEC_PUSH(checker->arena, &wanted_args,
                           FreyaType *, target);
            if (source->kind == FREYA_TYPE_DYNAMIC &&
                source->struct_name != NULL) {
                const FreyaTraitDecl *trait =
                    freya_checker_find_trait(checker,
                                             source->struct_name);
                if (trait != NULL) {
                    FreyaVec methods;
                    size_t method_index;
                    freya_vec_init(&methods,
                                   sizeof(FreyaDynamicMethod));
                    freya_checker_dynamic_methods(
                        checker, trait, &source->type_args,
                        &methods);
                    for (method_index = 0;
                         method_index < methods.count;
                         method_index++) {
                        const FreyaDynamicMethod *entry =
                            (const FreyaDynamicMethod *)
                                freya_vec_get(&methods,
                                              method_index);
                        if (!freya_checker_is_convert_trait_name(
                                entry->trait->name) ||
                            strcmp(entry->method->name,
                                   "convert") != 0 ||
                            entry->trait_args.count != 1 ||
                            !freya_type_equal(
                                *(FreyaType **)freya_vec_get(
                                    &entry->trait_args, 0),
                                target)) {
                            continue;
                        }
                        if (found) {
                            ambiguous = 1;
                            continue;
                        }
                        expr->trait_name = entry->trait->name;
                        expr->variant_index = method_index;
                        expr->callee_function = entry->method;
                        if (entry->method->params.count > 0) {
                            expr->inclusive =
                                ((const FreyaParam *)freya_vec_get(
                                     &entry->method->params, 0))
                                    ->is_mutable;
                        }
                        found = 1;
                    }
                }
            }
            for (trait_index = 0;
                 source->kind != FREYA_TYPE_DYNAMIC &&
                 trait_index < checker->program->traits.count;
                 trait_index++) {
                const FreyaTraitDecl *trait =
                    (const FreyaTraitDecl *)freya_vec_get(
                        &checker->program->traits, trait_index);
                FreyaTraitMethodMatch match;
                int candidate_ambiguous = 0;
                if (!freya_checker_is_convert_trait_name(
                        trait->name) ||
                    !freya_checker_find_trait_method_in_for(
                        checker, source, trait->name, "convert",
                        &wanted_args, &match,
                        &candidate_ambiguous)) {
                    continue;
                }
                if (candidate_ambiguous) {
                    ambiguous = 1;
                }
                if (match.implement != NULL &&
                    match.implement->type_params.count > 0 &&
                    !freya_checker_bounds_satisfied(
                        checker, &match.implement->type_params,
                        &match.implement_args)) {
                    if (!bound_failed) {
                        failed_match = match;
                        bound_failed = 1;
                    }
                    continue;
                }
                if (found) {
                    ambiguous = 1;
                    continue;
                }
                chosen_match = match;
                found = 1;
            }
            if (found && source->kind != FREYA_TYPE_DYNAMIC) {
                annotate_convert_match(checker, expr,
                                       &chosen_match, source);
            }
            if (!found && bound_failed) {
                freya_checker_check_bounds(
                    checker, &failed_match.implement->type_params,
                    &failed_match.implement_args, expr->span,
                    "convert");
                annotate_convert_match(checker, expr,
                                       &failed_match, source);
                found = 1;
            }
            if (ambiguous) {
                char source_buffer[160];
                char target_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                    "conversion from %s to %s is ambiguous: more "
                    "than one Convert implement provides it",
                    freya_type_name(source, source_buffer,
                                    sizeof source_buffer),
                    freya_type_name(target, target_buffer,
                                    sizeof target_buffer));
            } else if (!found) {
                char source_buffer[160];
                char target_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "no conversion from %s to %s; a custom "
                    "conversion is declared with 'IMPLEMENT "
                    "Convert OF %s FOR %s'",
                    freya_type_name(source, source_buffer,
                                    sizeof source_buffer),
                    freya_type_name(target, target_buffer,
                                    sizeof target_buffer),
                    freya_type_name(target, target_buffer,
                                    sizeof target_buffer),
                    freya_type_name(source, source_buffer,
                                    sizeof source_buffer));
            }
            result = target;
        }
        break;
    }
    case FREYA_EXPR_UNSAFE: {
        int saved_unsafe = checker->in_unsafe;
        checker->in_unsafe = 1;
        result = freya_checker_check_expr(checker, expr->left, expected);
        checker->in_unsafe = saved_unsafe;
        break;
    }
    case FREYA_EXPR_FUNCTION_REF:
        result = freya_checker_check_function_ref(checker, expr,
                                                  expected);
        break;
    case FREYA_EXPR_UNARY: {
        FreyaType *operand = freya_checker_check_expr(checker, expr->left, NULL);
        if (expr->op == FREYA_OP_NOT) {
            if (operand->kind != FREYA_TYPE_BOOLEAN &&
                operand->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_OPERATOR, "not requires a boolean operand");
            }
            result = freya_checker_make_type(checker, FREYA_TYPE_BOOLEAN, expr->span);
        } else if (expr->op == FREYA_OP_BIT_NOT) {
            if (!freya_kind_is_integer(operand->kind) &&
                operand->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_OPERATOR,
                                   "~ requires an integer operand");
                result = freya_checker_error_type(checker, expr->span);
            } else {
                result = operand;
            }
        } else {
            FreyaTraitMethodMatch tmatch;
            if (expr->op == FREYA_OP_NEG &&
                (freya_checker_is_trait_receiver_type(operand) ||
                 operand->kind == FREYA_TYPE_PARAM) &&
                freya_checker_find_trait_method_in(
                    checker, operand, "Neg", "neg", &tmatch) &&
                (tmatch.implement != NULL ||
                 operand->kind == FREYA_TYPE_PARAM)) {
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
                        checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                        expr->op == FREYA_OP_NEG
                            ? "unary - requires a signed numeric operand "
                              "(integer, i32, float, or f32), or a Neg implement "
                              "for its exact type; unsigned values have "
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
        result = freya_checker_check_binary(checker, expr);
        break;
    case FREYA_EXPR_CALL:
        result = freya_checker_check_call(checker, expr, expected);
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
                    checker, expr->right->span, FREYA_DIAG_TYPE_MISMATCH,
                    "map index must be %s, found %s",
                    freya_type_name(key, key_buffer,
                                    sizeof key_buffer),
                    freya_type_name(index, name_buffer,
                                    sizeof name_buffer));
            }
            result = *(FreyaType **)freya_vec_get(&base->type_args, 1);
        } else {
            if (index->kind != FREYA_TYPE_INTEGER &&
                index->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->right->span,
                    FREYA_DIAG_TYPE_MISMATCH,
                     "index must be integer");
            }
            if (base->kind == FREYA_TYPE_ARRAY) {
                result = base->elem;
            } else if (base->kind == FREYA_TYPE_STRING) {
                result = freya_checker_make_type(checker, FREYA_TYPE_CHARACTER, expr->span);
            } else {
                if (base->kind != FREYA_TYPE_ERROR) {
                    char name_buffer[160];
                    freya_checker_diag(checker, expr->span,
                        FREYA_DIAG_TYPE_INVALID,
                        "cannot index a value of type %s",
                         freya_type_name(base, name_buffer, sizeof name_buffer));
                }
                result = freya_checker_error_type(checker, expr->span);
            }
        }
        break;
    }
    case FREYA_EXPR_FIELD: {
        /* SELF.field in a constructor reads one field, not the
           whole value: suppress the whole-SELF definite check
           for the base and check this field instead. A property
           or unknown member keeps the whole check, because a
           getter may read any field. */
        int self_field = checker->constructor != NULL &&
            expr->left != NULL &&
            expr->left->kind == FREYA_EXPR_NAME &&
            expr->left->text != NULL &&
            strcmp(expr->left->text, "SELF") == 0 &&
            freya_checker_is_constructor_self(
                checker,
                freya_checker_find_symbol(checker, "SELF")) &&
            freya_checker_constructor_field_index(checker,
                                                  expr->text) >= 0;
        FreyaType *base;
        if (self_field) {
            checker->constructor->suppress_self_whole++;
        }
        base = freya_checker_check_expr(checker, expr->left, NULL);
        if (self_field) {
            checker->constructor->suppress_self_whole--;
            freya_checker_constructor_read_field(checker, expr->span,
                                                 expr->text);
        }
        result = freya_checker_error_type(checker, expr->span);
        if (base->kind == FREYA_TYPE_TUPLE) {
            if (expr->text != NULL) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                    "tuple %s has no field '%s'; use a numeric index "
                    "such as .0",
                    freya_type_name(base, name_buffer,
                                    sizeof name_buffer),
                    expr->text);
            } else if (expr->variant_index >= base->params.count) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_INVALID,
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
                checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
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
                        freya_checker_annotation_use_site(
                            checker, expr->span,
                            &field->annotations, "FIELD",
                            field->name, NULL);
                        if (!freya_checker_field_accessible(
                                checker, decl, field->is_pub)) {
                            freya_checker_diag_private_member(
                                checker, expr->span, "field",
                                decl->name, field->name,
                                decl->is_class);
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
                            checker, expr->span, FREYA_DIAG_CONSTRUCTOR_FIELDS,
                            "property '%s' of class '%s' is "
                            "write-only; it declares a setter but "
                            "no getter",
                            expr->text, decl->name);
                        found = 1;
                    }
                }
            }
            if (!found) {
                const char *names[64];
                size_t name_count = 0;
                const char *suggestion = NULL;
                char display_name[160];
                if (decl != NULL) {
                    size_t k;
                    name_count = decl->fields.count < 64
                                     ? decl->fields.count
                                     : 64;
                    for (k = 0; k < name_count; k++) {
                        names[k] =
                            ((const FreyaStructField *)
                                 freya_vec_get(&decl->fields, k))
                                ->name;
                    }
                    suggestion = freya_checker_suggest_candidate(
                        expr->text, names, name_count);
                }
                if (suggestion != NULL) {
                    char help[192];
                    snprintf(help, sizeof help,
                             "did you mean '%s'?", suggestion);
                    freya_checker_diag_ex(
                        checker, expr->span,
                            FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                            "no such field", help,
                        "structure '%s' has no field '%s'",
                        freya_display_qualified_name(
                            base->struct_name, display_name,
                            sizeof display_name),
                        expr->text);
                } else {
                    freya_checker_diag_ex(
                        checker, expr->span,
                            FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                            "no such field", NULL,
                        "structure '%s' has no field '%s'",
                        freya_display_qualified_name(
                            base->struct_name, display_name,
                            sizeof display_name),
                        expr->text);
                }
            }
        } else if (base->kind == FREYA_TYPE_DYNAMIC) {
            char name_buffer[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                "trait object %s has no field '%s'; only trait methods are accessible through a dynamic value",
                freya_type_name(base, name_buffer, sizeof name_buffer),
                expr->text == NULL ? "?" : expr->text);
        } else if (base->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                 "field access requires a structure, found %s",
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
        if (expr->type_args.count == 1) {
            /* EMPTY ARRAY OF T carries its element type. */
            FreyaType *declared =
                *(FreyaType **)freya_vec_get(&expr->type_args, 0);
            freya_checker_validate_type(checker, declared, 0,
                                        "an empty array type");
            if (elem == NULL) {
                elem = declared;
            }
        }
        if (expr->args.count == 0 && elem == NULL) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_CANNOT_INFER,
                 "cannot infer the element type of an empty array literal; "
                 "annotate the declaration or write EMPTY ARRAY OF "
                 "with the element type");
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
    case FREYA_EXPR_CONSTRUCTION: {
        const FreyaStructDecl *decl = freya_checker_find_struct(checker, expr->text);
        if (decl == NULL) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_NAME_UNKNOWN_TYPE,
                "unknown structure '%s'", expr->text);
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
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                 expr->module_alias);
        }
        if (decl->type_params.count == 0 && expr->type_args.count > 0) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "structure '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            expr->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "generic structure '%s' requires %zu explicit type argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        if (expr->type_args.count == decl->type_params.count) {
            freya_checker_check_bounds(checker, &decl->type_params,
                                       &expr->type_args, expr->span,
                                       decl->name);
        }
        if (!expr->is_constructor_construction) {
            for (i = 0; i < decl->fields.count; i++) {
                const FreyaStructField *field =
                    (const FreyaStructField *)freya_vec_get(
                        &decl->fields, i);
                if (!freya_checker_field_accessible(checker, decl,
                                                    field->is_pub)) {
                    if (decl->is_class) {
                        freya_checker_diag_ex(
                            checker, expr->span,
                                FREYA_DIAG_PRIVACY_PRIVATE, "private fields",
                            "declare a 'PUBLIC CONSTRUCTOR' in the "
                            "class, or make the fields 'PUBLIC'",
                            "class '%s' has private fields and no constructor, so it cannot be constructed outside the class body",
                            decl->name);
                    } else {
                        freya_checker_diag_ex(
                            checker, expr->span,
                                FREYA_DIAG_PRIVACY_PRIVATE, "private fields",
                            "declare the fields 'PUBLIC', or "
                            "construct it inside the declaring "
                            "module behind a public function",
                            "structure '%s' has private fields, so it cannot be constructed outside the declaring module",
                            decl->name);
                    }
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
            } else if (decl->type_params.count > 0) {
                /* Wrong type-argument count, already
                   reported: the field type is unknowable,
                   not the bare parameter name. */
                field_type =
                    freya_checker_error_type(checker, expr->span);
            }
            for (j = 0; j < expr->fields.count; j++) {
                FreyaFieldInit *init =
                    (FreyaFieldInit *)freya_vec_get(&expr->fields, j);
                if (strcmp(init->name, field->name) == 0) {
                    if (field->is_reference) {
                        freya_checker_reference_kind_allowed(
                            checker, field_type, init->span,
                            "a reference field");
                        freya_checker_check_reference_expr(
                            checker, init->value, field_type, 1,
                            "a reference field initializer");
                    } else {
                        FreyaType *actual =
                            freya_checker_check_expr(
                                checker, init->value, field_type);
                        freya_checker_expect_type(
                            checker, init->value->span, field_type,
                            actual, "field type mismatch");
                    }
                    found = 1;
                }
            }
            if (!found && expr->is_constructor_construction) {
                /* The constructor prologue supplies no fields:
                   an omitted field takes its initializer, or a
                   placeholder definite assignment proves is
                   assigned in the body before any read or
                   exit. */
                if (field->initializer != NULL) {
                    expr->construction_omits_fields = 1;
                }
            } else if (!found && field->initializer != NULL &&
                       !expr->construction_has_positional) {
                /* Named construction may omit a field with an
                   initializer; the compiler evaluates it fresh
                   for this construction. */
                expr->construction_omits_fields = 1;
            } else if (!found) {
                char help[256];
                snprintf(help, sizeof help,
                         "add '%s: value' to the construction",
                         field->name);
                freya_checker_diag_ex(
                    checker, expr->span,
                        FREYA_DIAG_TYPE_MISMATCH, "missing field", help,
                    "construction is missing field '%s': "
                    "expected every field of '%s' to be set",
                    field->name, decl->name);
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
                freya_checker_diag(checker, init->span,
                    FREYA_DIAG_NAME_UNKNOWN_MEMBER,
                    "structure '%s' has no field '%s'",
                     decl->name, init->name);
                freya_checker_check_expr(checker, init->value, NULL);
            }
            if (duplicate) {
                freya_checker_diag(checker, init->span,
                    FREYA_DIAG_CONSTRUCTOR_FIELDS, "field '%s' is set twice",
                     init->name);
            }
        }
        if (decl->type_params.count > 0 &&
            expr->type_args.count != decl->type_params.count) {
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_STRUCT, expr->span);
        result->struct_name = decl->name;
        for (i = 0; i < expr->type_args.count &&
                    i < decl->type_params.count;
             i++) {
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
    case FREYA_EXPR_CONDITIONAL: {
        FreyaType *condition = freya_checker_check_expr(checker, expr->left, NULL);
        FreyaType *then_type;
        FreyaType *else_type;
        if (condition->kind != FREYA_TYPE_BOOLEAN &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, expr->left->span,
                FREYA_DIAG_TYPE_MISMATCH,
                 "conditional condition must be boolean");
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
        if ((start->kind != FREYA_TYPE_INTEGER &&
             start->kind != FREYA_TYPE_ERROR) ||
            (end->kind != FREYA_TYPE_INTEGER &&
             end->kind != FREYA_TYPE_ERROR)) {
            freya_checker_diag(checker, expr->span,
                FREYA_DIAG_TYPE_BOUND, "range bounds must be integer");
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
            if (bound->kind != FREYA_TYPE_INTEGER &&
                bound->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_BOUND, "slice bounds must be integer");
            }
        }
        if (expr->has_end) {
            FreyaType *bound = freya_checker_check_expr(checker, expr->right, NULL);
            if (bound->kind != FREYA_TYPE_INTEGER &&
                bound->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(checker, expr->span,
                    FREYA_DIAG_TYPE_BOUND, "slice bounds must be integer");
            }
        }
        if (base->kind == FREYA_TYPE_ARRAY ||
            base->kind == FREYA_TYPE_STRING) {
            result = base;
        } else {
            if (base->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                     "cannot slice a value of type %s",
                     freya_type_name(base, name_buffer,
                                     sizeof name_buffer));
            }
            result = freya_checker_error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_ENUM_VARIANT:
        result = freya_checker_check_enum_variant(checker, expr, expected);
        break;
    case FREYA_EXPR_MATCH: {
        FreyaType *scrutinee = freya_checker_check_expr(checker, expr->left, NULL);
        result = freya_checker_check_match_arms(
            checker, expr->left, scrutinee, &expr->arms, expected,
            1, expr->span, NULL);
        break;
    }
    case FREYA_EXPR_OTHERWISE: {
        FreyaType *operand = freya_checker_check_expr(checker, expr->left, NULL);
        int is_option = (operand->kind == FREYA_TYPE_ENUM ||
                         operand->kind == FREYA_TYPE_STRUCT) &&
                        operand->struct_name != NULL &&
                        strcmp(operand->struct_name, "Maybe") == 0 &&
                        operand->type_args.count == 1;
        int is_result = (operand->kind == FREYA_TYPE_ENUM ||
                         operand->kind == FREYA_TYPE_STRUCT) &&
                        operand->struct_name != NULL &&
                        strcmp(operand->struct_name, "Result") == 0 &&
                        operand->type_args.count == 2;
        const char *form = expr->otherwise_absent ? "ABSENT" : "ERROR";
        result = freya_checker_error_type(checker, expr->span);
        if ((expr->otherwise_absent && !is_option) ||
            (!expr->otherwise_absent && !is_result)) {
            if (operand->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                    "'OTHERWISE %s' requires %s operand, found %s",
                    form,
                    expr->otherwise_absent ? "a Maybe OF T"
                                           : "a Result OF T AND E",
                    freya_type_name(operand, name_buffer,
                                    sizeof name_buffer));
            }
            break;
        }
        expr->otherwise_is_result = is_result;
        expr->variant_index = 1; /* None / Failure */
        if (checker->return_type == NULL) {
            freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_OPERATOR,
                               "'OTHERWISE %s' is only valid inside "
                               "a function",
                               form);
            break;
        }
        {
            FreyaType *returned = checker->return_type;
            int return_option =
                (returned->kind == FREYA_TYPE_ENUM ||
                 returned->kind == FREYA_TYPE_STRUCT) &&
                returned->struct_name != NULL &&
                strcmp(returned->struct_name, "Maybe") == 0 &&
                returned->type_args.count == 1;
            int return_result =
                (returned->kind == FREYA_TYPE_ENUM ||
                 returned->kind == FREYA_TYPE_STRUCT) &&
                returned->struct_name != NULL &&
                strcmp(returned->struct_name, "Result") == 0 &&
                returned->type_args.count == 2;
            char operand_name[160];
            char return_name[160];
            if (returned->kind == FREYA_TYPE_VOID &&
                checker->yield_type == NULL) {
                /* Explicit panic boundary: a void function,
                   main included, has nowhere to return the
                   Failure or None, so it becomes a runtime
                   error carrying the error value at this
                   point. */
                expr->otherwise_boundary = 1;
                expr->otherwise_return = NULL;
                result = *(FreyaType **)freya_vec_get(
                    &operand->type_args, 0);
                break;
            }
            if (is_option && !return_option) {
                freya_checker_diag_ex(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "cannot propagate None here",
                    "return Maybe OF T from the enclosing "
                    "function, or handle the None case with "
                    "MATCH",
                    "'OTHERWISE ABSENT' on %s requires the "
                    "enclosing function to return Maybe OF T, "
                    "but '%s' returns %s",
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
                freya_checker_diag_ex(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "cannot propagate Failure here",
                    "return Result OF T AND E with the same error "
                    "type from the enclosing function, or "
                    "handle the Failure case with match",
                    "'OTHERWISE ERROR' on %s requires the "
                    "enclosing function to return Result OF T AND E "
                    "with the same error type, but '%s' "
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
                char operand_error[160];
                char return_error[160];
                freya_checker_diag_ex(
                    checker, expr->span, FREYA_DIAG_TYPE_MISMATCH,
                    "cannot propagate Failure here",
                    "make the enclosing function return the "
                    "same error type, or handle the Failure "
                    "case with match",
                    "'OTHERWISE ERROR' error type mismatch: "
                    "operand %s has error type %s, but '%s' "
                    "returns %s with error type %s",
                    freya_type_name(operand, operand_name,
                                    sizeof operand_name),
                    freya_type_name(
                        *(FreyaType **)freya_vec_get(
                            &operand->type_args, 1),
                        operand_error, sizeof operand_error),
                    checker->function_name == NULL
                        ? "?"
                        : checker->function_name,
                    freya_type_name(returned, return_name,
                                    sizeof return_name),
                    freya_type_name(
                        *(FreyaType **)freya_vec_get(
                            &returned->type_args, 1),
                        return_error, sizeof return_error));
                break;
            }
            expr->otherwise_return =
                freya_checker_clone_type(checker, returned);
            if (expr->otherwise_return->kind == FREYA_TYPE_STRUCT) {
                expr->otherwise_return->kind = FREYA_TYPE_ENUM;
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
                inner_type->kind != FREYA_TYPE_BOOLEAN &&
                inner_type->kind != FREYA_TYPE_STRING &&
                inner_type->kind != FREYA_TYPE_CHARACTER &&
                inner_type->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, inner->span, FREYA_DIAG_TYPE_INVALID,
                    "cannot interpolate a value of type %s; only "
                    "numeric, boolean, character, and string values "
                    "interpolate",
                    freya_type_name(inner_type, name_buffer,
                                    sizeof name_buffer));
            }
            if (part->format_width > 1000 ||
                part->format_precision > 1000) {
                freya_checker_diag(
                    checker, inner->span, FREYA_DIAG_TYPE_MISMATCH,
                    "format width and precision must be at most 1000");
            }
            if (part->format_precision >= 0 &&
                !freya_kind_is_float(inner_type->kind) &&
                inner_type->kind != FREYA_TYPE_STRING &&
                inner_type->kind != FREYA_TYPE_CHARACTER &&
                inner_type->kind != FREYA_TYPE_ERROR) {
                freya_checker_diag(
                    checker, inner->span, FREYA_DIAG_TYPE_INVALID,
                    "format precision applies to float, f32, string, "
                    "and character values");
            }
        }
        result = freya_checker_make_type(checker, FREYA_TYPE_STRING,
                                         expr->span);
        break;
    }
    case FREYA_EXPR_METHOD_CALL: {
        if (expr->left != NULL && expr->left->kind == FREYA_EXPR_NAME &&
            strcmp(expr->left->text, "std") == 0 &&
            freya_checker_lookup_symbol(checker, "std", expr->span) == NULL) {
            size_t arg_index;
            freya_checker_diag_removed_std(checker, expr->span,
                                           expr->text);
            for (arg_index = 0; arg_index < expr->args.count;
                 arg_index++) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args,
                                                 arg_index),
                    NULL);
            }
            result = freya_checker_error_type(checker, expr->span);
            break;
        }
        result = freya_checker_check_method_call(checker, expr);
        break;
    }
    default:
        result = freya_checker_error_type(checker, expr->span);
        break;
    }
    expr->type = result;
    return result;
}

/* The expected type guides deferred literals and overload
   selection; it never converts. A concrete, bounded, subtrait, or
   iterable value where a SHARED DYNAMIC type is expected is a
   plain type mismatch at the context that threaded the expected
   type, and the written form is value AS SHARED DYNAMIC Trait. */
FreyaType *freya_checker_check_expr(FreyaChecker *checker, FreyaExpr *expr,
                                    FreyaType *expected) {
    FreyaType *result;
    if (checker->ast_depth >= FREYA_MAX_AST_DEPTH + 3) {
        if (!checker->ast_depth_reported) {
            checker->ast_depth_reported = 1;
            freya_checker_diag(checker, expr->span,
                               FREYA_DIAG_PARSE_TOO_DEEP,
                               "expression is nested too deeply");
        }
        result = freya_checker_error_type(checker, expr->span);
        expr->type = result;
        return result;
    }
    checker->ast_depth++;
    result = check_expr_inner(checker, expr, expected);
    checker->ast_depth--;
    expr->type = result;
    return result;
}

