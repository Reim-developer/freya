#include "checker/internal.h"

/* Trait objects: dynamic Trait types, object safety, the explicit
   AS conversion from concrete, abstract, supertrait-dynamic, and
   iterable values, and method calls through the vtable. The
   conversion is never implicit: an expected SHARED DYNAMIC type
   does not box or upcast a value, so the allocation and the
   aliasing are written where they happen.

   A dynamic value is a shared heap object (like an array): copying a
   dynamic value aliases the same concrete value, so a mutable variable self method
   call through one alias is visible through every alias. This is
   the one place class/struct copy semantics do not apply, and it
   is what makes cycles through a dynamic value collectable by the
   ordinary cycle collector.

   Object safety: a trait is dynamic-able when every method in its
   supertrait closure takes self or mutable variable self and mentions Self
   nowhere else -- not in another parameter and not in the return
   type. That excludes Add/Eq/Ord/Neg and friends, whose signatures
   are about a second value of the same unknown concrete type.
   Hash is excluded because its method is not callable. Marker
   traits with no methods are allowed; the vtable is empty. */

void freya_checker_dynamic_methods(FreyaChecker *checker,
                               const FreyaTraitDecl *trait,
                               const FreyaVec *args, FreyaVec *out) {
    FreyaVec closure;
    size_t i;
    size_t j;
    freya_vec_init(&closure, sizeof(FreyaBound));
    freya_checker_trait_supertrait_bounds(checker, trait, args,
                                          &closure);
    for (i = 0; i < closure.count; i++) {
        const FreyaBound *bound =
            (const FreyaBound *)freya_vec_get(&closure, i);
        const FreyaTraitDecl *super =
            freya_checker_find_trait(checker, bound->trait_name);
        if (super == NULL) {
            continue;
        }
        for (j = 0; j < super->methods.count; j++) {
            FreyaDynamicMethod entry;
            entry.trait = super;
            entry.method = (const FreyaFunction *)freya_vec_get(
                &super->methods, j);
            entry.trait_args = bound->type_args;
            FREYA_VEC_PUSH(checker->arena, out, FreyaDynamicMethod, entry);
        }
    }
    for (j = 0; j < trait->methods.count; j++) {
        FreyaDynamicMethod entry;
        size_t k;
        entry.trait = trait;
        entry.method =
            (const FreyaFunction *)freya_vec_get(&trait->methods, j);
        freya_vec_init(&entry.trait_args, sizeof(FreyaType *));
        if (args != NULL) {
            for (k = 0; k < args->count; k++) {
                FREYA_VEC_PUSH(checker->arena, &entry.trait_args,
                               FreyaType *,
                               *(FreyaType **)freya_vec_get(args, k));
            }
        }
        FREYA_VEC_PUSH(checker->arena, out, FreyaDynamicMethod, entry);
    }
}

static int dynamic_trait_args_equal(const FreyaVec *left,
                                    const FreyaVec *right) {
    size_t i;
    if (left->count != right->count) {
        return 0;
    }
    for (i = 0; i < left->count; i++) {
        if (!freya_type_equal(
                *(FreyaType *const *)freya_vec_get(left, i),
                *(FreyaType *const *)freya_vec_get(right, i))) {
            return 0;
        }
    }
    return 1;
}

static int type_mentions_self(const FreyaType *type) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_PARAM && type->struct_name != NULL &&
        strcmp(type->struct_name, "SELF") == 0) {
        return 1;
    }
    if (type_mentions_self(type->elem) ||
        type_mentions_self(type->return_type)) {
        return 1;
    }
    for (i = 0; i < type->type_args.count; i++) {
        if (type_mentions_self(
                *(FreyaType *const *)freya_vec_get(&type->type_args,
                                                   i))) {
            return 1;
        }
    }
    for (i = 0; i < type->params.count; i++) {
        if (type_mentions_self(
                *(FreyaType *const *)freya_vec_get(&type->params, i))) {
            return 1;
        }
    }
    return 0;
}

/* Diagnoses every object-safety violation of a dynamic trait type. */
static void check_object_safety(FreyaChecker *checker,
                                const FreyaTraitDecl *trait,
                                const FreyaVec *args, FreyaSpan span) {
    FreyaVec methods;
    size_t i;
    if (strcmp(trait->name, "Hash") == 0) {
        freya_checker_diag(
            checker, span, FREYA_DIAG_TYPE_BOUND,
            "SHARED DYNAMIC Hash is not allowed: Hash is a marker bound whose "
            "method is not callable, so a trait object could not "
            "dispatch anything");
        return;
    }
    freya_vec_init(&methods, sizeof(FreyaDynamicMethod));
    freya_checker_dynamic_methods(checker, trait, args, &methods);
    for (i = 0; i < methods.count; i++) {
        const FreyaDynamicMethod *entry =
            (const FreyaDynamicMethod *)freya_vec_get(&methods, i);
        const FreyaFunction *method = entry->method;
        size_t j;
        for (j = 1; j < method->params.count; j++) {
            const FreyaParam *param =
                (const FreyaParam *)freya_vec_get(&method->params, j);
            if (type_mentions_self(param->type)) {
                freya_checker_diag(
                    checker, span, FREYA_DIAG_TYPE_BOUND,
                    "SHARED DYNAMIC %s is not allowed: method '%s' of trait "
                    "'%s' takes SELF as parameter '%s', but the "
                    "concrete type behind a trait object is unknown "
                    "at the call site; object-safe methods mention "
                    "SELF only as the receiver",
                    trait->name, method->name, entry->trait->name,
                    param->name);
            }
        }
        if (type_mentions_self(method->return_type)) {
            freya_checker_diag(
                checker, span, FREYA_DIAG_TYPE_BOUND,
                "SHARED DYNAMIC %s is not allowed: method '%s' of trait '%s' "
                "returns SELF, but the concrete type behind a trait "
                "object is unknown at the call site; object-safe "
                "methods mention SELF only as the receiver",
                trait->name, method->name, entry->trait->name);
        }
    }
}

void freya_checker_validate_dynamic_type(FreyaChecker *checker,
                                     FreyaType *type) {
    const FreyaTraitDecl *trait;
    size_t i;
    if (type->module_alias != NULL) {
        freya_checker_diag(checker, type->span,
            FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                           type->module_alias);
        return;
    }
    trait = freya_checker_find_trait(checker, type->struct_name);
    if (trait == NULL) {
        freya_checker_diag(
            checker, type->span, FREYA_DIAG_NAME_UNKNOWN_TYPE,
            "unknown trait '%s' in dynamic type; dynamic requires a trait, "
            "as in SHARED DYNAMIC Show",
            type->struct_name == NULL ? "?" : type->struct_name);
        return;
    }
    if (type->type_args.count != trait->type_params.count) {
        freya_checker_diag(
            checker, type->span, FREYA_DIAG_TYPE_BOUND,
            "SHARED DYNAMIC %s requires %zu type argument(s), found %zu",
            trait->name, trait->type_params.count,
            type->type_args.count);
    }
    for (i = 0; i < type->type_args.count; i++) {
        freya_checker_validate_type(
            checker, *(FreyaType **)freya_vec_get(&type->type_args, i),
            0, "a dynamic type argument");
    }
    freya_checker_check_bounds(checker, &trait->type_params,
                               &type->type_args, type->span,
                               trait->name);
    check_object_safety(checker, trait, &type->type_args, type->span);
}

int freya_checker_dynamic_iterator_elem(FreyaChecker *checker,
                                    const FreyaType *type,
                                    FreyaType **elem_out,
                                    size_t *slot_out) {
    const FreyaTraitDecl *trait;
    FreyaVec methods;
    size_t i;
    if (type->kind != FREYA_TYPE_DYNAMIC) {
        return 0;
    }
    trait = freya_checker_find_trait(checker, type->struct_name);
    if (trait == NULL) {
        return 0;
    }
    freya_vec_init(&methods, sizeof(FreyaDynamicMethod));
    freya_checker_dynamic_methods(checker, trait, &type->type_args,
                              &methods);
    for (i = 0; i < methods.count; i++) {
        const FreyaDynamicMethod *entry =
            (const FreyaDynamicMethod *)freya_vec_get(&methods, i);
        if (strcmp(entry->trait->name, "Iterator") == 0 &&
            strcmp(entry->method->name, "next") == 0 &&
            entry->trait_args.count == 1) {
            *elem_out =
                *(FreyaType **)freya_vec_get(&entry->trait_args, 0);
            *slot_out = i;
            return 1;
        }
    }
    return 0;
}

/* Rewrites expr in place into a conversion node whose operand is a
   copy of the original expression. */
static FreyaExpr *wrap_coercion(FreyaChecker *checker, FreyaExpr *expr,
                                FreyaType *expected, int mode) {
    FreyaExpr *original =
        (FreyaExpr *)freya_arena_alloc(checker->arena, sizeof *original);
    *original = *expr;
    expr->kind = FREYA_EXPR_DYNAMIC_COERCE;
    expr->left = original;
    expr->right = NULL;
    expr->text = NULL;
    expr->module_alias = NULL;
    expr->resolved_name = NULL;
    expr->trait_name = expected->struct_name;
    expr->type = expected;
    expr->core_method = -1;
    expr->is_field_call = 0;
    expr->is_new_expr = 0;
    expr->is_constructor_construction = 0;
    expr->qualified_call = 0;
    expr->std_id = FREYA_STD_NONE;
    expr->variant_index = (size_t)-1;
    expr->dynamic_mode = mode;
    expr->is_reference_context = 0;
    expr->reference_wrap = 0;
    expr->is_reference_result = 0;
    expr->identity_equality = 0;
    expr->receiver_is_reference = 0;
    expr->receiver_is_reference_self = 0;
    expr->receiver_is_place = 0;
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dynamic_vtable, sizeof(FreyaDynamicVtableEntry));
    return original;
}

static void push_entry(FreyaChecker *checker, FreyaExpr *expr,
                       const char *name, const char *trait_name,
                       int slot) {
    FreyaDynamicVtableEntry entry;
    memset(&entry, 0, sizeof entry);
    entry.name = name;
    entry.trait_name = trait_name;
    entry.slot = slot;
    freya_vec_init(&entry.type_args, sizeof(FreyaType *));
    FREYA_VEC_PUSH(checker->arena, &expr->dynamic_vtable,
                   FreyaDynamicVtableEntry, entry);
}

FreyaType *freya_checker_convert_dynamic_as(FreyaChecker *checker,
                                          FreyaExpr *expr,
                                          FreyaType *expected,
                                          FreyaType *actual) {
    const FreyaTraitDecl *trait;
    FreyaVec methods;
    FreyaBound bound;
    size_t i;
    char expected_name[192];
    char actual_name[192];
    if (expected == NULL || expected->kind != FREYA_TYPE_DYNAMIC ||
        actual->kind == FREYA_TYPE_ERROR ||
        freya_type_equal(expected, actual)) {
        return actual;
    }
    trait = freya_checker_find_trait(checker, expected->struct_name);
    if (trait == NULL || expected->module_alias != NULL) {
        return actual; /* diagnosed where the type was written */
    }
    freya_type_name(expected, expected_name, sizeof expected_name);
    freya_type_name(actual, actual_name, sizeof actual_name);
    memset(&bound, 0, sizeof bound);
    bound.trait_name = expected->struct_name;
    bound.type_args = expected->type_args;
    bound.span = expr->span;
    freya_vec_init(&methods, sizeof(FreyaDynamicMethod));
    freya_checker_dynamic_methods(checker, trait, &expected->type_args,
                              &methods);

    if (actual->kind == FREYA_TYPE_DYNAMIC) {
        /* Upcast: dynamic Sub converts to dynamic Super when Super is a
           supertrait of Sub with matching arguments. */
        const FreyaTraitDecl *source =
            freya_checker_find_trait(checker, actual->struct_name);
        FreyaVec closure;
        FreyaVec source_methods;
        int allowed = 0;
        freya_vec_init(&closure, sizeof(FreyaBound));
        freya_checker_trait_supertrait_bounds(
            checker, source, &actual->type_args, &closure);
        for (i = 0; i < closure.count; i++) {
            if (freya_checker_bound_equal(
                    (const FreyaBound *)freya_vec_get(&closure, i),
                    &bound)) {
                allowed = 1;
            }
        }
        if (!allowed) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_BOUND,
                "cannot convert %s to %s: %s is not a supertrait of "
                "%s, and a trait object cannot change its trait",
                actual_name, expected_name, expected->struct_name,
                actual->struct_name);
            return expected;
        }
        freya_vec_init(&source_methods, sizeof(FreyaDynamicMethod));
        freya_checker_dynamic_methods(checker, source, &actual->type_args,
                                  &source_methods);
        wrap_coercion(checker, expr, expected, FREYA_DYNAMIC_UPCAST);
        for (i = 0; i < methods.count; i++) {
            const FreyaDynamicMethod *want =
                (const FreyaDynamicMethod *)freya_vec_get(&methods, i);
            size_t j;
            int slot = -1;
            for (j = 0; j < source_methods.count; j++) {
                const FreyaDynamicMethod *have =
                    (const FreyaDynamicMethod *)freya_vec_get(
                        &source_methods, j);
                if (have->trait == want->trait &&
                    strcmp(have->method->name, want->method->name) ==
                        0 &&
                    dynamic_trait_args_equal(&have->trait_args,
                                             &want->trait_args)) {
                    /* Trait arguments distinguish the two
                       Convert entries of a trait with Convert
                       supertraits for different targets. */
                    slot = (int)j;
                }
            }
            push_entry(checker, expr, NULL, want->trait->name, slot);
        }
        return expected;
    }

    {
        int is_container = actual->kind == FREYA_TYPE_ARRAY ||
                           actual->kind == FREYA_TYPE_MAP ||
                           actual->kind == FREYA_TYPE_SET;
        int concrete = actual->kind == FREYA_TYPE_STRUCT ||
                       actual->kind == FREYA_TYPE_ENUM ||
                       is_container;
        if (is_container &&
            strcmp(expected->struct_name, "Iterator") == 0 &&
            freya_checker_find_trait_implement_for(
                checker, actual, expected->struct_name,
                &expected->type_args, NULL, NULL, NULL) == NULL) {
            /* No exact-form Iterator implement: the iterable
               conversion below supplies the builtin iterator. */
            concrete = 0;
        }
        if (concrete) {
            if ((is_container &&
                 freya_checker_find_trait_implement_for(
                     checker, actual, expected->struct_name,
                     &expected->type_args, NULL, NULL,
                     NULL) == NULL) ||
                !freya_checker_type_satisfies(checker, actual,
                                             &bound)) {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_BOUND,
                    "type %s does not implement trait %s, so it cannot "
                    "convert to %s",
                    actual_name, expected->struct_name, expected_name);
                return expected;
            }
            wrap_coercion(checker, expr, expected, FREYA_DYNAMIC_CONCRETE);
            for (i = 0; i < methods.count; i++) {
                const FreyaDynamicMethod *entry =
                    (const FreyaDynamicMethod *)freya_vec_get(&methods, i);
                FreyaTraitMethodMatch match;
                char receiver_name[512];
                char buffer[1536];
                FreyaDynamicVtableEntry *pushed;
                size_t j;
                if (!freya_checker_find_trait_method_in_for(
                        checker, actual, entry->trait->name,
                        entry->method->name, &entry->trait_args,
                        &match, NULL) ||
                    match.implement == NULL) {
                    freya_checker_diag(
                        checker, expr->span, FREYA_DIAG_TYPE_BOUND,
                        "type %s does not implement trait %s, so it "
                        "cannot convert to %s",
                        actual_name, entry->trait->name, expected_name);
                    push_entry(checker, expr, NULL, entry->trait->name,
                               -1);
                    continue;
                }
                freya_type_mangled_name(match.implement->receiver,
                                        receiver_name,
                                        sizeof receiver_name);
                if (strcmp(entry->method->name, "convert") == 0 &&
                    match.implement->trait_args.count == 1) {
                    /* Convert OF Target: the target is part of
                       the lowered name, matching monomorphize
                       lowering. */
                    char target_name[512];
                    freya_type_mangled_name(
                        *(FreyaType **)freya_vec_get(
                            &match.implement->trait_args, 0),
                        target_name, sizeof target_name);
                    snprintf(buffer, sizeof buffer,
                             "%s.%s.convert OF %s", receiver_name,
                             entry->trait->name, target_name);
                } else {
                    snprintf(buffer, sizeof buffer, "%s.%s.%s",
                             receiver_name, entry->trait->name,
                             entry->method->name);
                }
                push_entry(checker, expr,
                           freya_arena_strdup(checker->arena, buffer),
                           entry->trait->name, -1);
                pushed = (FreyaDynamicVtableEntry *)freya_vec_get(
                    &expr->dynamic_vtable, expr->dynamic_vtable.count - 1);
                for (j = 0; j < match.implement_args.count; j++) {
                    FREYA_VEC_PUSH(
                        checker->arena, &pushed->type_args, FreyaType *,
                        *(FreyaType **)freya_vec_get(
                            &match.implement_args, j));
                }
            }
            return expected;
        }
    }

    if (actual->kind == FREYA_TYPE_PARAM) {
        if (!freya_checker_type_satisfies(checker, actual, &bound)) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_BOUND,
                "type parameter %s is not bounded by %s, so it "
                "cannot convert to %s; add a %s bound",
                actual_name, expected->struct_name, expected_name,
                expected->struct_name);
            return expected;
        }
        wrap_coercion(checker, expr, expected, FREYA_DYNAMIC_ABSTRACT);
        for (i = 0; i < methods.count; i++) {
            const FreyaDynamicMethod *entry =
                (const FreyaDynamicMethod *)freya_vec_get(&methods, i);
            FreyaDynamicVtableEntry *pushed;
            size_t j;
            push_entry(checker, expr, entry->method->name,
                       entry->trait->name, -1);
            /* The entry trait arguments ride in type_args
               until the monomorphizer resolves the abstract
               receiver: a Convert entry must select the
               implement for its target when the concrete
               receiver converts to several. Resolution
               replaces them with the implement arguments. */
            pushed = (FreyaDynamicVtableEntry *)freya_vec_get(
                &expr->dynamic_vtable,
                expr->dynamic_vtable.count - 1);
            for (j = 0; j < entry->trait_args.count; j++) {
                FREYA_VEC_PUSH(
                    checker->arena, &pushed->type_args, FreyaType *,
                    *(FreyaType **)freya_vec_get(
                        &entry->trait_args, j));
            }
        }
        return expected;
    }

    if (strcmp(expected->struct_name, "Iterator") == 0 &&
        expected->type_args.count == 1) {
        /* Any iterable value converts to dynamic Iterator OF T: the
           concrete value is the iterator state, and next pulls
           from it. This covers generator Iterator OF T values,
           arrays, strings, ranges, maps, and sets. */
        FreyaType *elem = NULL;
        FreyaType *want =
            *(FreyaType **)freya_vec_get(&expected->type_args, 0);
        if (actual->kind == FREYA_TYPE_ITERATOR) {
            elem = actual->elem;
        } else if (actual->kind == FREYA_TYPE_ARRAY ||
                   actual->kind == FREYA_TYPE_STRING ||
                   actual->kind == FREYA_TYPE_RANGE ||
                   actual->kind == FREYA_TYPE_MAP ||
                   actual->kind == FREYA_TYPE_SET) {
            freya_checker_iterable_elem(checker, expr, actual, &elem);
        }
        if (elem != NULL && freya_type_equal(elem, want)) {
            wrap_coercion(checker, expr, expected,
                          FREYA_DYNAMIC_ITERATOR);
            push_entry(checker, expr, NULL, "Iterator", -1);
            return expected;
        }
        if (elem != NULL) {
            char elem_name[160];
            char want_name[160];
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_BOUND,
                "cannot convert %s to %s: it iterates %s, not %s",
                actual_name, expected_name,
                freya_type_name(elem, elem_name, sizeof elem_name),
                freya_type_name(want, want_name, sizeof want_name));
            return expected;
        }
    }

    freya_checker_diag(
        checker, expr->span, FREYA_DIAG_TYPE_BOUND,
        "cannot convert %s to %s: only a structure, enumeration, "
        "ARRAY, Map, or Set value implementing %s in its exact "
        "form, a type parameter bounded by %s, a "
        "dynamic value of a subtrait, or an iterable value "
        "converting to a dynamic Iterator converts to a trait "
        "object",
        actual_name, expected_name, expected->struct_name,
        expected->struct_name);
    return expected;
}

int freya_checker_check_dynamic_method_call(FreyaChecker *checker,
                                        FreyaExpr *expr,
                                        FreyaType *receiver,
                                        FreyaType **result_out) {
    const FreyaTraitDecl *trait =
        freya_checker_find_trait(checker, receiver->struct_name);
    FreyaVec methods;
    size_t i;
    if (trait == NULL) {
        return 0;
    }
    freya_vec_init(&methods, sizeof(FreyaDynamicMethod));
    freya_checker_dynamic_methods(checker, trait, &receiver->type_args,
                              &methods);
    {
        /* A dynamic trait with Convert supertraits for two
           targets has two convert entries; an unqualified
           convert call cannot choose between them. */
        const FreyaDynamicMethod *first = NULL;
        int ambiguous = 0;
        for (i = 0; i < methods.count; i++) {
            const FreyaDynamicMethod *entry =
                (const FreyaDynamicMethod *)freya_vec_get(
                    &methods, i);
            if (strcmp(entry->method->name, expr->text) != 0) {
                continue;
            }
            if (first == NULL) {
                first = entry;
            } else if (first->trait != entry->trait ||
                       !dynamic_trait_args_equal(
                           &first->trait_args,
                           &entry->trait_args)) {
                ambiguous = 1;
            }
        }
        if (ambiguous) {
            char name_buffer[160];
            if (strcmp(expr->text, "convert") == 0) {
                freya_checker_diag_ex(
                    checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                    "ambiguous convert method",
                    "state the target with 'AS', as in "
                    "'value AS Target'",
                    "method 'convert' is ambiguous for type %s: "
                    "it converts to more than one target",
                    freya_type_name(receiver, name_buffer,
                                    sizeof name_buffer));
            } else {
                freya_checker_diag(
                    checker, expr->span, FREYA_DIAG_TYPE_INVALID,
                    "method '%s' is ambiguous for type %s: more "
                    "than one trait implement provides it",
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
            *result_out =
                freya_checker_error_type(checker, expr->span);
            return 1;
        }
    }
    for (i = 0; i < methods.count; i++) {
        const FreyaDynamicMethod *entry =
            (const FreyaDynamicMethod *)freya_vec_get(&methods, i);
        FreyaTraitMethodMatch match;
        FreyaVec params;
        FreyaVec empty_params;
        FreyaVec empty_args;
        size_t j;
        if (strcmp(entry->method->name, expr->text) != 0) {
            continue;
        }
        if (expr->type_args.count > 0) {
            freya_checker_diag(
                checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "trait method '%s' takes no explicit type arguments",
                expr->text);
            for (j = 0; j < expr->type_args.count; j++) {
                freya_checker_validate_type(
                    checker,
                    *(FreyaType **)freya_vec_get(&expr->type_args, j),
                    0, "a type argument");
            }
            expr->type_args.count = 0;
        }
        if (entry->method->params.count > 0) {
            const FreyaParam *self_param =
                (const FreyaParam *)freya_vec_get(
                    &entry->method->params, 0);
            expr->inclusive = self_param->is_mutable;
            freya_checker_check_receiver_mode(
                checker, expr, self_param, expr->text, 0);
        }
        expr->is_reference_result =
            entry->method->return_is_reference;
        memset(&match, 0, sizeof match);
        match.trait = entry->trait;
        match.method = entry->method;
        match.trait_args = entry->trait_args;
        params = freya_checker_trait_signature_params(checker, &match,
                                                      receiver);
        freya_vec_init(&empty_params, sizeof(FreyaTypeParam));
        freya_vec_init(&empty_args, sizeof(FreyaType *));
        freya_checker_normalize_args(checker, expr, &params, 1,
                                     &empty_params, &empty_args,
                                     "method", expr->text, 0);
        expr->trait_name = entry->trait->name;
        expr->variant_index = i;
        if (strcmp(entry->method->name, "convert") == 0 &&
            freya_checker_is_convert_trait_name(
                entry->trait->name) &&
            entry->trait_args.count == 1) {
            expr->convert_type = *(FreyaType **)freya_vec_get(
                &entry->trait_args, 0);
        }
        *result_out = freya_checker_substitute_trait_type(
            checker, &match, receiver, entry->method->return_type);
        return 1;
    }
    return 0;
}
