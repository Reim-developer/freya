#include "checker/internal.h"

/* Traits: bound validation and satisfaction, supertrait closure,
   trait method lookup and dispatch annotation. A trait method
   call on an abstract receiver records the trait on the
   expression and leaves resolved_name NULL for the monomorphizer
   to resolve per instantiation; dynamic trait objects live in
   checker_dynamic.c. */

const FreyaTraitDecl *freya_checker_find_trait(
    const FreyaChecker *checker, const char *name) {
    return (const FreyaTraitDecl *)freya_checker_find_decl(
        &checker->trait_index, &checker->program->traits, name);
}

int freya_checker_is_builtin_trait_name(const char *name) {
    return name != NULL &&
           (strcmp(name, "Add") == 0 || strcmp(name, "Sub") == 0 ||
            strcmp(name, "Mul") == 0 || strcmp(name, "Div") == 0 ||
            strcmp(name, "Mod") == 0 || strcmp(name, "Neg") == 0 ||
            strcmp(name, "Eq") == 0 || strcmp(name, "Ord") == 0 ||
            strcmp(name, "Iterator") == 0 ||
            strcmp(name, "Hash") == 0);
}

static const FreyaTypeParam *find_param_in(const FreyaVec *params,
                                           const char *name) {
    size_t i;
    if (params == NULL || name == NULL) {
        return NULL;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (strcmp(param->name, name) == 0) {
            return param;
        }
    }
    return NULL;
}

const FreyaTypeParam *freya_checker_find_type_param(
    const FreyaChecker *checker, const char *name) {
    const FreyaTypeParam *param =
        find_param_in(checker->type_params, name);
    if (param == NULL) {
        param = find_param_in(checker->extra_type_params, name);
    }
    return param;
}

/* Type parameters visible inside a trait declaration: the trait
   parameters plus Self, bounded by the trait itself. */
FreyaVec *freya_checker_trait_context(FreyaChecker *checker,
                                      const FreyaTraitDecl *trait) {
    FreyaVec *context =
        (FreyaVec *)freya_arena_alloc(checker->arena, sizeof *context);
    FreyaTypeParam self_param;
    FreyaBound bound;
    size_t i;
    freya_vec_init(context, sizeof(FreyaTypeParam));
    for (i = 0; i < trait->type_params.count; i++) {
        FREYA_VEC_PUSH(checker->arena, context, FreyaTypeParam,
                       *(FreyaTypeParam *)freya_vec_get(
                           &trait->type_params, i));
    }
    memset(&self_param, 0, sizeof self_param);
    self_param.name = "SELF";
    self_param.span = trait->span;
    freya_vec_init(&self_param.bounds, sizeof(FreyaBound));
    memset(&bound, 0, sizeof bound);
    bound.trait_name = trait->name;
    bound.span = trait->span;
    freya_vec_init(&bound.type_args, sizeof(FreyaType *));
    for (i = 0; i < trait->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&trait->type_params, i);
        FreyaType *arg = freya_checker_make_type(
            checker, FREYA_TYPE_PARAM, param->span);
        arg->struct_name = param->name;
        FREYA_VEC_PUSH(checker->arena, &bound.type_args, FreyaType *, arg);
    }
    FREYA_VEC_PUSH(checker->arena, &self_param.bounds, FreyaBound, bound);
    /* Self is also bounded by every supertrait, so a default
       method may call supertrait methods on self. Supertrait
       arguments are written in terms of the trait parameters and
       stay as written. The closure helper is defined below. */
    {
        FreyaVec closure;
        size_t j;
        freya_vec_init(&closure, sizeof(FreyaBound));
        freya_checker_trait_supertrait_bounds(checker, trait, NULL,
                                              &closure);
        for (j = 0; j < closure.count; j++) {
            FREYA_VEC_PUSH(checker->arena, &self_param.bounds,
                           FreyaBound,
                           *(FreyaBound *)freya_vec_get(&closure, j));
        }
    }
    FREYA_VEC_PUSH(checker->arena, context, FreyaTypeParam, self_param);
    return context;
}

static char *bound_name(const FreyaBound *bound, char *buffer,
                        size_t size) {
    size_t used;
    size_t i;
    snprintf(buffer, size, "%s",
             bound->trait_name == NULL ? "?" : bound->trait_name);
    if (bound->type_args.count > 0) {
        used = strlen(buffer);
        if (used + 1 < size) {
            snprintf(buffer + used, size - used, " OF ");
        }
        for (i = 0; i < bound->type_args.count; i++) {
            char inner[128];
            freya_type_name(
                *(FreyaType *const *)freya_vec_get(&bound->type_args, i),
                inner, sizeof inner);
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, "%s%s",
                         i == 0 ? "" : " AND ", inner);
            }
        }
        used = strlen(buffer);
        if (used + 1 < size) {
            (void)used;
        }
    }
    return buffer;
}

/* Clones a bound substituting type parameters in its arguments. */
static FreyaBound substitute_bound(FreyaChecker *checker,
                                   const FreyaBound *bound,
                                   const FreyaVec *params,
                                   const FreyaVec *args) {
    FreyaBound result = *bound;
    size_t i;
    freya_vec_init(&result.type_args, sizeof(FreyaType *));
    for (i = 0; i < bound->type_args.count; i++) {
        FREYA_VEC_PUSH(
            checker->arena, &result.type_args, FreyaType *,
            freya_checker_substitute_type(
                checker,
                *(FreyaType **)freya_vec_get(&bound->type_args, i),
                params, args));
    }
    return result;
}


int freya_checker_bound_equal(const FreyaBound *left,
                              const FreyaBound *right) {
    size_t i;
    if (left->trait_name == NULL || right->trait_name == NULL ||
        strcmp(left->trait_name, right->trait_name) != 0 ||
        left->type_args.count != right->type_args.count) {
        return 0;
    }
    for (i = 0; i < left->type_args.count; i++) {
        if (!freya_type_equal(
                *(FreyaType *const *)freya_vec_get(&left->type_args, i),
                *(FreyaType *const *)freya_vec_get(&right->type_args,
                                                   i))) {
            return 0;
        }
    }
    return 1;
}

static void supertrait_bounds_depth(FreyaChecker *checker,
                                    const FreyaTraitDecl *trait,
                                    const FreyaVec *args, FreyaVec *out,
                                    int depth) {
    size_t i;
    if (trait == NULL || depth > 64) {
        return;
    }
    for (i = 0; i < trait->supertraits.count; i++) {
        const FreyaBound *super = (const FreyaBound *)freya_vec_get(
            &trait->supertraits, i);
        FreyaBound bound = *super;
        const FreyaTraitDecl *super_decl;
        size_t j;
        int duplicate = 0;
        if (args != NULL &&
            args->count == trait->type_params.count) {
            bound = substitute_bound(checker, super,
                                     &trait->type_params, args);
        }
        for (j = 0; j < out->count; j++) {
            if (freya_checker_bound_equal(
                    &bound,
                    (const FreyaBound *)freya_vec_get(out, j))) {
                duplicate = 1;
            }
        }
        if (duplicate) {
            continue;
        }
        FREYA_VEC_PUSH(checker->arena, out, FreyaBound, bound);
        super_decl =
            freya_checker_find_trait(checker, bound.trait_name);
        supertrait_bounds_depth(checker, super_decl, &bound.type_args,
                                out, depth + 1);
    }
}

void freya_checker_trait_supertrait_bounds(FreyaChecker *checker,
                                           const FreyaTraitDecl *trait,
                                           const FreyaVec *args,
                                           FreyaVec *out) {
    supertrait_bounds_depth(checker, trait, args, out, 0);
}

/* Validates a supertrait list: each supertrait exists with the
   right argument count, no duplicates, no cycle back to the
   trait itself, and no method name provided by two different
   traits in the closure (a diamond reaching the same trait with
   the same arguments is one provider, not a collision). The
   caller sets the trait type parameter context first. */
void freya_checker_validate_supertraits(FreyaChecker *checker,
                                        const FreyaTraitDecl *trait) {
    size_t i;
    size_t j;
    FreyaVec closure;
    for (i = 0; i < trait->supertraits.count; i++) {
        const FreyaBound *bound = (const FreyaBound *)freya_vec_get(
            &trait->supertraits, i);
        const FreyaTraitDecl *super;
        if (bound->trait_name != NULL &&
            strcmp(bound->trait_name, "Function") == 0) {
            freya_checker_diag(
                checker, bound->span,
                FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "'Function' is reserved for the function type "
                "Function(IMMUTABLE VALUE A) returns B and cannot name a trait");
            continue;
        }
        if (bound->module_alias != NULL) {
            freya_checker_diag(checker, bound->span,
                FREYA_DIAG_MODULE_NOT_FOUND,
                               "unknown module '%s'",
                               bound->module_alias);
            continue;
        }
        super = freya_checker_find_trait(checker, bound->trait_name);
        if (super == NULL) {
            freya_checker_diag(checker, bound->span,
                FREYA_DIAG_NAME_UNKNOWN_TYPE,
                               "unknown supertrait '%s' of trait '%s'",
                               bound->trait_name, trait->name);
            continue;
        }
        for (j = 0; j < i; j++) {
            const FreyaBound *other =
                (const FreyaBound *)freya_vec_get(&trait->supertraits,
                                                  j);
            if (other->trait_name != NULL &&
                strcmp(other->trait_name, bound->trait_name) == 0 &&
                (freya_checker_bound_equal(other, bound) ||
                 !freya_checker_is_convert_trait_name(
                     bound->trait_name))) {
                /* Convert supertraits for different targets
                   are distinct: AS states the target. */
                freya_checker_diag(
                    checker, bound->span, FREYA_DIAG_NAME_DUPLICATE,
                    "supertrait '%s' is declared twice on trait '%s'",
                    bound->trait_name, trait->name);
            }
        }
        if (bound->type_args.count != super->type_params.count) {
            freya_checker_diag(
                checker, bound->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "supertrait '%s' requires %zu type argument(s), "
                "found %zu",
                super->name, super->type_params.count,
                bound->type_args.count);
        }
        for (j = 0; j < bound->type_args.count; j++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&bound->type_args, j), 0,
                "a supertrait type argument");
        }
        freya_checker_check_bounds(checker, &super->type_params,
                                   &bound->type_args, bound->span,
                                   super->name);
    }
    freya_vec_init(&closure, sizeof(FreyaBound));
    freya_checker_trait_supertrait_bounds(checker, trait, NULL,
                                          &closure);
    for (i = 0; i < closure.count; i++) {
        const FreyaBound *bound =
            (const FreyaBound *)freya_vec_get(&closure, i);
        if (bound->trait_name != NULL && trait->name != NULL &&
            strcmp(bound->trait_name, trait->name) == 0) {
            freya_checker_diag(
                checker, trait->span, FREYA_DIAG_TYPE_MISMATCH,
                "trait '%s' is its own supertrait; supertrait declarations must not cycle",
                trait->name);
            return;
        }
    }
    /* Method name collisions across the closure and the trait's
       own methods: an unqualified call could not choose. */
    for (i = 0; i < closure.count; i++) {
        const FreyaBound *bound =
            (const FreyaBound *)freya_vec_get(&closure, i);
        const FreyaTraitDecl *super =
            freya_checker_find_trait(checker, bound->trait_name);
        size_t m;
        if (super == NULL) {
            continue;
        }
        for (m = 0; m < super->methods.count; m++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(&super->methods,
                                                     m);
            size_t k;
            for (k = 0; k < trait->methods.count; k++) {
                const FreyaFunction *own =
                    (const FreyaFunction *)freya_vec_get(
                        &trait->methods, k);
                if (strcmp(own->name, method->name) == 0 &&
                    !(strcmp(method->name, "convert") == 0 &&
                      freya_checker_is_convert_trait_name(
                          trait->name) &&
                      freya_checker_is_convert_trait_name(
                          super->name))) {
                    freya_checker_diag(
                        checker, own->span, FREYA_DIAG_NAME_DUPLICATE,
                        "method '%s' of trait '%s' collides with "
                        "the method of the same name in supertrait "
                        "'%s'",
                        own->name, trait->name, super->name);
                }
            }
            for (k = 0; k < i; k++) {
                const FreyaBound *other_bound =
                    (const FreyaBound *)freya_vec_get(&closure, k);
                const FreyaTraitDecl *other =
                    freya_checker_find_trait(
                        checker, other_bound->trait_name);
                size_t n;
                if (other == NULL ||
                    freya_checker_bound_equal(bound, other_bound)) {
                    continue;
                }
                for (n = 0; n < other->methods.count; n++) {
                    const FreyaFunction *other_method =
                        (const FreyaFunction *)freya_vec_get(
                            &other->methods, n);
                    if (strcmp(other_method->name, method->name) ==
                            0 &&
                        !(strcmp(method->name, "convert") == 0 &&
                          freya_checker_is_convert_trait_name(
                              super->name) &&
                          freya_checker_is_convert_trait_name(
                              other->name))) {
                        /* Convert supertraits for different
                           targets both provide convert; AS
                           states the target and an unqualified
                           convert call is ambiguous there. */
                        freya_checker_diag(
                            checker, trait->span, FREYA_DIAG_TYPE_INVALID,
                            "method '%s' is provided by both "
                            "supertraits '%s' and '%s' of trait "
                            "'%s'; rename one of them",
                            method->name, other->name, super->name,
                            trait->name);
                    }
                }
            }
        }
    }
}

/* An implement of a trait requires the receiver to implement every
   supertrait, with the supertrait arguments substituted from the
   implement trait arguments. */
void freya_checker_check_implement_supertraits(FreyaChecker *checker,
                                          const FreyaImplementDecl *implement,
                                          const FreyaTraitDecl *trait) {
    FreyaVec closure;
    size_t i;
    freya_vec_init(&closure, sizeof(FreyaBound));
    freya_checker_trait_supertrait_bounds(checker, trait,
                                          &implement->trait_args, &closure);
    for (i = 0; i < closure.count; i++) {
        const FreyaBound *bound =
            (const FreyaBound *)freya_vec_get(&closure, i);
        if (!freya_checker_type_satisfies(checker, implement->receiver,
                                          bound)) {
            char type_buffer[160];
            char bound_buffer[192];
            freya_checker_diag(
                checker, implement->span, FREYA_DIAG_TYPE_BOUND,
                "implement of trait '%s' for type %s requires %s to implement supertrait %s; add that implement or the bounds it needs",
                trait->name,
                freya_type_name(implement->receiver, type_buffer,
                                sizeof type_buffer),
                freya_type_name(implement->receiver, type_buffer,
                                sizeof type_buffer),
                bound_name(bound, bound_buffer, sizeof bound_buffer));
        }
    }
}

/* Hashable key and element types: immutable scalars, strings,
   ranges, tuples of hashable types, and enums whose payloads are
   all hashable. Floats are excluded (NaN), as are arrays, maps,
   sets, structs, functions, and iterators, whose identity or
   mutation would make a stored hash unstable. An abstract type
   parameter is hashable only with an explicit Hash bound.

   A recursive enumeration is hashable coinductively, as it is
   comparable in scalar_equality_type_seen: re-entering a
   declaration already being checked is not new evidence
   against hashability, because every value of the type is
   finite and hashing descends its payloads to a leaf. The
   re-entry still checks the type arguments the declaration
   actually hashes through, so an instantiation that reaches
   a float payload through a different instantiation of the
   same declaration (Bad OF integer wrapping Bad OF float,
   say) stays non-hashable, and an instantiation that
   expands its arguments on every unfolding terminates
   instead of unfolding forever. A parameter the payloads never hash
   through does not constrain the instantiation: an
   enumeration that ignores its parameter is hashable at
   every instantiation, float included, because no value of
   it contains one. */

typedef struct {
    const FreyaEnumDecl *decl;
    size_t param;
} HashableParamSeen;

/* Whether the named parameter occurs in a position hashing
   descends: a tuple field, an enum payload, or a type
   argument of an enumeration whose corresponding parameter
   is itself hashed through. Occurrences inside containers
   do not count: a container payload is non-hashable on its
   own, whatever it holds. */
static int hashable_param_relevant(FreyaChecker *checker,
                                   const FreyaEnumDecl *decl,
                                   size_t param, FreyaVec *seen);

static int hashable_type_mentions(FreyaChecker *checker,
                                  const FreyaType *type,
                                  const char *param_name,
                                  FreyaVec *seen) {
    size_t i;
    if (type == NULL) return 0;
    if (type->kind == FREYA_TYPE_PARAM) {
        return type->struct_name != NULL &&
               strcmp(type->struct_name, param_name) == 0;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (hashable_type_mentions(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params,
                                                       i),
                    param_name, seen)) {
                return 1;
            }
        }
        return 0;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaEnumDecl *decl =
            freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) return 0;
        for (i = 0; i < type->type_args.count &&
                    i < decl->type_params.count;
             i++) {
            if (hashable_param_relevant(checker, decl, i, seen) &&
                hashable_type_mentions(
                    checker,
                    *(FreyaType *const *)freya_vec_get(
                        &type->type_args, i),
                    param_name, seen)) {
                return 1;
            }
        }
    }
    return 0;
}

/* Least fixed point: a parameter reached only through its own
   declaration's recursion, with no payload hashing through it
   directly, is not relevant. The seen set is the path being
   explored, so a cycle answers irrelevant and a direct
   occurrence elsewhere in the declaration still counts. */
static int hashable_param_relevant(FreyaChecker *checker,
                                   const FreyaEnumDecl *decl,
                                   size_t param, FreyaVec *seen) {
    const FreyaTypeParam *type_param;
    size_t i;
    size_t mark = seen->count;
    int relevant = 0;
    for (i = 0; i < seen->count; i++) {
        const HashableParamSeen *entry =
            (const HashableParamSeen *)freya_vec_get(seen, i);
        if (entry->decl == decl && entry->param == param) {
            return 0;
        }
    }
    {
        HashableParamSeen entry;
        entry.decl = decl;
        entry.param = param;
        FREYA_VEC_PUSH(checker->arena, seen, HashableParamSeen,
                       entry);
    }
    type_param = (const FreyaTypeParam *)freya_vec_get(
        &decl->type_params, param);
    for (i = 0; i < decl->variants.count && !relevant; i++) {
        const FreyaEnumVariant *variant =
            (const FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                    i);
        relevant = hashable_type_mentions(checker, variant->payload,
                                          type_param->name, seen);
    }
    seen->count = mark;
    return relevant;
}

static int hashable_seen(FreyaChecker *checker,
                         const FreyaType *type, FreyaVec *seen) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_INTEGER:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_BOOLEAN:
    case FREYA_TYPE_CHARACTER:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_RANGE:
        return 1;
    case FREYA_TYPE_TUPLE:
        for (i = 0; i < type->params.count; i++) {
            if (!hashable_seen(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params,
                                                       i),
                    seen)) {
                return 0;
            }
        }
        return 1;
    case FREYA_TYPE_ENUM: {
        const FreyaEnumDecl *decl;
        if (checker == NULL) return 0;
        decl = freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) return 0;
        for (i = 0; i < seen->count; i++) {
            if (*(const FreyaEnumDecl *const *)freya_vec_get(
                    seen, i) == decl) {
                /* Coinductive re-entry: the payload templates
                   are already being checked; only the
                   arguments this instantiation hashes through
                   are new evidence. */
                size_t j;
                for (j = 0; j < type->type_args.count; j++) {
                    FreyaVec relevance_seen;
                    if (j < decl->type_params.count) {
                        freya_vec_init(&relevance_seen,
                                       sizeof(HashableParamSeen));
                        if (!hashable_param_relevant(
                                checker, decl, j,
                                &relevance_seen)) {
                            continue;
                        }
                    }
                    if (!hashable_seen(
                            checker,
                            *(FreyaType *const *)freya_vec_get(
                                &type->type_args, j),
                            seen)) {
                        return 0;
                    }
                }
                return 1;
            }
        }
        FREYA_VEC_PUSH(checker->arena, seen, const FreyaEnumDecl *,
                       decl);
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaEnumVariant *variant =
                (const FreyaEnumVariant *)freya_vec_get(&decl->variants,
                                                        i);
            FreyaType *payload = variant->payload;
            if (payload == NULL) continue;
            if (decl->type_params.count > 0 &&
                type->type_args.count == decl->type_params.count) {
                payload = freya_checker_substitute_type(
                    checker, payload, &decl->type_params,
                    &type->type_args);
            }
            if (!hashable_seen(checker, payload, seen)) {
                return 0;
            }
        }
        return 1;
    }
    case FREYA_TYPE_PARAM: {
        const FreyaTypeParam *param;
        if (checker == NULL) return 0;
        param = freya_checker_find_type_param(checker,
                                              type->struct_name);
        if (param == NULL) return 0;
        for (i = 0; i < param->bounds.count; i++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&param->bounds, i);
            if (bound->trait_name != NULL &&
                strcmp(bound->trait_name, "Hash") == 0) {
                return 1;
            }
        }
        return 0;
    }
    default:
        return 0;
    }
}

int freya_checker_type_is_hashable(FreyaChecker *checker,
                                   const FreyaType *type) {
    FreyaVec seen;
    freya_vec_init(&seen, sizeof(const FreyaEnumDecl *));
    return hashable_seen(checker, type, &seen);
}

static int primitive_satisfies(const FreyaType *type,
                               const char *trait_name) {
    int numeric = freya_kind_is_numeric(type->kind);
    if (strcmp(trait_name, "Eq") == 0) {
        size_t i;
        if (numeric || type->kind == FREYA_TYPE_BOOLEAN ||
            type->kind == FREYA_TYPE_STRING ||
            type->kind == FREYA_TYPE_CHARACTER ||
            type->kind == FREYA_TYPE_RANGE) {
            return 1;
        }
        if (type->kind == FREYA_TYPE_ARRAY) {
            return type->elem != NULL &&
                   primitive_satisfies(type->elem, trait_name);
        }
        if (type->kind == FREYA_TYPE_MAP) {
            return type->type_args.count == 2 &&
                   primitive_satisfies(
                       *(FreyaType *const *)freya_vec_get(
                           &type->type_args, 1),
                       trait_name);
        }
        if (type->kind == FREYA_TYPE_SET) {
            return type->type_args.count == 1 &&
                   primitive_satisfies(
                       *(FreyaType *const *)freya_vec_get(
                           &type->type_args, 0),
                       trait_name);
        }
        if (type->kind == FREYA_TYPE_TUPLE) {
            for (i = 0; i < type->params.count; i++) {
                if (!primitive_satisfies(
                        *(FreyaType *const *)freya_vec_get(
                            &type->params, i),
                        trait_name)) {
                    return 0;
                }
            }
            return 1;
        }
        return 0;
    }
    if (strcmp(trait_name, "Ord") == 0) {
        return numeric || type->kind == FREYA_TYPE_STRING ||
               type->kind == FREYA_TYPE_CHARACTER;
    }
    if (strcmp(trait_name, "Add") == 0) {
        return numeric || type->kind == FREYA_TYPE_STRING;
    }
    if (strcmp(trait_name, "Sub") == 0 ||
        strcmp(trait_name, "Mul") == 0 ||
        strcmp(trait_name, "Div") == 0) {
        return numeric;
    }
    if (strcmp(trait_name, "Neg") == 0) {
        return freya_kind_is_signed_integer(type->kind) ||
               freya_kind_is_float(type->kind);
    }
    if (strcmp(trait_name, "Mod") == 0) {
        return freya_kind_is_integer(type->kind);
    }
    if (strcmp(trait_name, "Hash") == 0) {
        return freya_checker_type_is_hashable(NULL, type);
    }
    return 0;
}

static int satisfies_depth(FreyaChecker *checker, const FreyaType *type,
                           const FreyaBound *bound, int depth);

int freya_checker_is_convert_trait_name(const char *trait_name) {
    size_t trait_length;
    if (trait_name == NULL) {
        return 0;
    }
    trait_length = strlen(trait_name);
    return strcmp(trait_name, "Convert") == 0 ||
           (trait_length > 8 &&
            strcmp(trait_name + trait_length - 8, ".Convert") == 0);
}

static int trait_args_equal(const FreyaVec *left,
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


int freya_checker_is_trait_receiver_type(const FreyaType *type) {
    return type != NULL &&
           (type->kind == FREYA_TYPE_STRUCT ||
            type->kind == FREYA_TYPE_ENUM ||
            type->kind == FREYA_TYPE_ARRAY ||
            type->kind == FREYA_TYPE_MAP ||
            type->kind == FREYA_TYPE_SET);
}

static int implement_param_index(const FreyaImplementDecl *implement,
                                 const FreyaType *type,
                                 size_t *index_out) {
    size_t i;
    if (type == NULL || type->kind != FREYA_TYPE_PARAM ||
        type->struct_name == NULL) {
        return 0;
    }
    for (i = 0; i < implement->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(
                &implement->type_params, i);
        if (strcmp(param->name, type->struct_name) == 0) {
            *index_out = i;
            return 1;
        }
    }
    return 0;
}

static int receiver_pattern_contains_param(
    const FreyaImplementDecl *implement, const FreyaType *type,
    int depth) {
    size_t index;
    size_t i;
    if (type == NULL || depth > 512) {
        return 0;
    }
    if (implement_param_index(implement, type, &index)) {
        return 1;
    }
    if (receiver_pattern_contains_param(implement, type->elem,
                                        depth + 1) ||
        receiver_pattern_contains_param(implement,
                                        type->return_type,
                                        depth + 1)) {
        return 1;
    }
    for (i = 0; i < type->type_args.count; i++) {
        if (receiver_pattern_contains_param(
                implement,
                *(FreyaType *const *)freya_vec_get(
                    &type->type_args, i),
                depth + 1)) {
            return 1;
        }
    }
    for (i = 0; i < type->params.count; i++) {
        if (receiver_pattern_contains_param(
                implement,
                *(FreyaType *const *)freya_vec_get(&type->params, i),
                depth + 1)) {
            return 1;
        }
    }
    return 0;
}

/* Unifies an implement receiver pattern with a receiver type.
   The implement parameters are the pattern variables; every
   other part must match exactly, including the SHARED form at
   every nesting level. A repeated parameter must bind the same
   type each time. Bindings are stored by parameter position. */
static int unify_receiver_pattern(
    const FreyaImplementDecl *implement, const FreyaType *pattern,
    const FreyaType *receiver, FreyaType **bindings, int depth) {
    size_t index;
    size_t i;
    if (pattern == NULL || receiver == NULL) {
        return pattern == receiver;
    }
    if (depth > 512) {
        return 0;
    }
    if (implement_param_index(implement, pattern, &index)) {
        if (bindings[index] == NULL) {
            bindings[index] = (FreyaType *)receiver;
            return 1;
        }
        return freya_type_equal(bindings[index], receiver);
    }
    if (!receiver_pattern_contains_param(implement, pattern, 0)) {
        return freya_type_equal(pattern, receiver);
    }
    if (pattern->kind != receiver->kind ||
        pattern->is_shared != receiver->is_shared ||
        pattern->type_args.count != receiver->type_args.count ||
        pattern->params.count != receiver->params.count ||
        (depth > 0 &&
         (pattern->binding_is_mutable !=
              receiver->binding_is_mutable ||
          pattern->binding_is_reference !=
              receiver->binding_is_reference)) ||
        (pattern->struct_name == NULL) !=
            (receiver->struct_name == NULL) ||
        (pattern->struct_name != NULL &&
         strcmp(pattern->struct_name, receiver->struct_name) != 0) ||
        (pattern->module_alias == NULL) !=
            (receiver->module_alias == NULL) ||
        (pattern->module_alias != NULL &&
         strcmp(pattern->module_alias, receiver->module_alias) != 0)) {
        return 0;
    }
    if (!unify_receiver_pattern(implement, pattern->elem,
                                receiver->elem, bindings,
                                depth + 1) ||
        !unify_receiver_pattern(implement, pattern->return_type,
                                receiver->return_type, bindings,
                                depth + 1)) {
        return 0;
    }
    for (i = 0; i < pattern->type_args.count; i++) {
        if (!unify_receiver_pattern(
                implement,
                *(FreyaType *const *)freya_vec_get(
                    &pattern->type_args, i),
                *(FreyaType *const *)freya_vec_get(
                    &receiver->type_args, i),
                bindings, depth + 1)) {
            return 0;
        }
    }
    for (i = 0; i < pattern->params.count; i++) {
        if (!unify_receiver_pattern(
                implement,
                *(FreyaType *const *)freya_vec_get(
                    &pattern->params, i),
                *(FreyaType *const *)freya_vec_get(
                    &receiver->params, i),
                bindings, depth + 1)) {
            return 0;
        }
    }
    return 1;
}

int freya_checker_unify_receiver_pattern(
    FreyaChecker *checker, const FreyaImplementDecl *implement,
    const FreyaType *receiver, FreyaVec *args_out) {
    FreyaType **bindings = (FreyaType **)freya_arena_alloc(
        checker->arena,
        sizeof(FreyaType *) *
            (implement->type_params.count == 0
                 ? 1
                 : implement->type_params.count));
    size_t j;
    memset(bindings, 0,
           sizeof(FreyaType *) *
               (implement->type_params.count == 0
                    ? 1
                    : implement->type_params.count));
    if (!unify_receiver_pattern(implement, implement->receiver,
                                receiver, bindings, 0)) {
        return 0;
    }
    freya_vec_init(args_out, sizeof(FreyaType *));
    for (j = 0; j < implement->type_params.count; j++) {
        if (bindings[j] == NULL) {
            return 0;
        }
        FREYA_VEC_PUSH(checker->arena, args_out, FreyaType *,
                       bindings[j]);
    }
    return 1;
}

/* Finds the implement of a trait for a structure, enumeration,
   or container receiver type. Bare and SHARED container forms
   are distinct receiver patterns.
   On success trait_args_out receives the implement trait arguments with
   implement parameters unified from the receiver, and implement_args_out the
   unified implement parameter arguments (empty for a non-generic implement).
   Either out vec may be NULL. When wanted_args is given, only an
   implement whose substituted trait arguments equal them matches:
   a receiver may implement Convert once per target, and the
   target selects the implement. Without wanted_args, several
   matching implements with different trait arguments set
   ambiguous_out, because an unqualified method call could not
   choose between them. */
const FreyaImplementDecl *freya_checker_find_trait_implement_for(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *trait_name, const FreyaVec *wanted_args,
    FreyaVec *trait_args_out, FreyaVec *implement_args_out,
    int *ambiguous_out) {
    const FreyaImplementDecl *found = NULL;
    FreyaVec found_trait_args;
    FreyaVec found_implement_args;
    size_t i;
    size_t j;
    if (ambiguous_out != NULL) {
        *ambiguous_out = 0;
    }
    if (!freya_checker_is_trait_receiver_type(receiver) ||
        trait_name == NULL) {
        return NULL;
    }
    freya_vec_init(&found_trait_args, sizeof(FreyaType *));
    freya_vec_init(&found_implement_args, sizeof(FreyaType *));
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(
                &checker->program->implement_blocks, i);
        FreyaVec candidate_trait_args;
        FreyaVec candidate_implement_args;
        if (implement->trait_name == NULL ||
            strcmp(implement->trait_name, trait_name) != 0 ||
            !freya_checker_is_trait_receiver_type(
                implement->receiver) ||
            implement->receiver->kind != receiver->kind ||
            implement->receiver->is_shared != receiver->is_shared) {
            continue;
        }
        freya_vec_init(&candidate_trait_args, sizeof(FreyaType *));
        freya_vec_init(&candidate_implement_args,
                       sizeof(FreyaType *));
        {
            FreyaType **bindings = (FreyaType **)freya_arena_alloc(
                checker->arena,
                sizeof(FreyaType *) *
                    (implement->type_params.count == 0
                         ? 1
                         : implement->type_params.count));
            int bound = 1;
            memset(bindings, 0,
                   sizeof(FreyaType *) *
                       (implement->type_params.count == 0
                            ? 1
                            : implement->type_params.count));
            if (!unify_receiver_pattern(implement,
                                        implement->receiver,
                                        receiver, bindings, 0)) {
                continue;
            }
            for (j = 0; j < implement->type_params.count; j++) {
                if (bindings[j] == NULL) {
                    bound = 0;
                    break;
                }
                FREYA_VEC_PUSH(checker->arena,
                               &candidate_implement_args,
                               FreyaType *, bindings[j]);
            }
            if (!bound) {
                continue;
            }
            for (j = 0; j < implement->trait_args.count; j++) {
                FREYA_VEC_PUSH(
                    checker->arena, &candidate_trait_args, FreyaType *,
                    freya_checker_substitute_type(
                        checker,
                        *(FreyaType **)freya_vec_get(
                            &implement->trait_args, j),
                        &implement->type_params,
                        &candidate_implement_args));
            }
        }
        if (wanted_args != NULL &&
            !trait_args_equal(&candidate_trait_args, wanted_args)) {
            continue;
        }
        if (found == NULL) {
            found = implement;
            found_trait_args = candidate_trait_args;
            found_implement_args = candidate_implement_args;
            if (wanted_args == NULL &&
                ambiguous_out == NULL) {
                break;
            }
            continue;
        }
        /* A second match: ambiguous when the caller did not
           name the trait arguments and they differ, and also
           when two implements claim the wanted arguments
           exactly (overlapping generic implements are
           rejected at declaration, so this is the different
           Convert traits case reaching one lookup). */
        if (ambiguous_out != NULL &&
            (wanted_args != NULL ||
             !trait_args_equal(&candidate_trait_args,
                               &found_trait_args))) {
            *ambiguous_out = 1;
        }
        if (wanted_args != NULL) {
            break;
        }
    }
    if (found != NULL) {
        if (trait_args_out != NULL) {
            *trait_args_out = found_trait_args;
        }
        if (implement_args_out != NULL) {
            *implement_args_out = found_implement_args;
        }
    }
    return found;
}

const FreyaImplementDecl *freya_checker_find_trait_implement(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *trait_name, FreyaVec *trait_args_out,
    FreyaVec *implement_args_out) {
    return freya_checker_find_trait_implement_for(
        checker, receiver, trait_name, NULL, trait_args_out,
        implement_args_out, NULL);
}


/* typing::AnyType from std/typing: the explicitly
   unconstrained bound. Every type satisfies it, it
   guarantees no capability, and it cannot be implemented
   by hand. Recognized by the written typing qualifier
   before loading and by the std typing declaration after
   the loader qualifies the name. */
int freya_checker_is_any_type_bound(FreyaChecker *checker,
                                    const FreyaBound *bound) {
    const FreyaTraitDecl *trait;
    size_t name_length;
    if (bound == NULL || bound->trait_name == NULL) {
        return 0;
    }
    if (bound->module_alias != NULL) {
        return strcmp(bound->trait_name, "AnyType") == 0 &&
               (strcmp(bound->module_alias, "typing") == 0 ||
                strcmp(bound->module_alias, "std::typing") == 0);
    }
    name_length = strlen(bound->trait_name);
    if (name_length < 8 ||
        strcmp(bound->trait_name + name_length - 8, ".AnyType") != 0) {
        return 0;
    }
    trait = freya_checker_find_trait(checker, bound->trait_name);
    if (trait == NULL || trait->file == NULL) {
        return 0;
    }
    {
        size_t file_length = strlen(trait->file);
        return file_length >= 11 &&
               strcmp(trait->file + file_length - 11,
                      "typing.frey") == 0;
    }
}

static int satisfies_depth(FreyaChecker *checker, const FreyaType *type,
                           const FreyaBound *bound, int depth);
static int bound_expr_satisfies(FreyaChecker *checker,
                                const FreyaType *type,
                                const FreyaBoundExpr *expr, int depth);

/* Whether a type parameter's own bound expression implies
   the needed one: T: integer or string may instantiate
   U: integer or string, and T: Show and Eq may instantiate
   U: Show. */
static int bound_expr_implies(FreyaChecker *checker,
                              const FreyaType *type,
                              const FreyaBoundExpr *own,
                              const FreyaBoundExpr *needed, int depth) {
    if (depth > 64 || own == NULL || needed == NULL) {
        return 0;
    }
    if (needed->kind == FREYA_BOUND_EXPR_AND) {
        return bound_expr_implies(checker, type, own, needed->left,
                                  depth + 1) &&
               bound_expr_implies(checker, type, own, needed->right,
                                  depth + 1);
    }
    if (own->kind == FREYA_BOUND_EXPR_OR) {
        return bound_expr_implies(checker, type, own->left, needed,
                                  depth + 1) &&
               bound_expr_implies(checker, type, own->right, needed,
                                  depth + 1);
    }
    if (needed->kind == FREYA_BOUND_EXPR_OR) {
        return bound_expr_implies(checker, type, own, needed->left,
                                  depth + 1) ||
               bound_expr_implies(checker, type, own, needed->right,
                                  depth + 1);
    }
    if (own->kind == FREYA_BOUND_EXPR_AND) {
        return bound_expr_implies(checker, type, own->left, needed,
                                  depth + 1) ||
               bound_expr_implies(checker, type, own->right, needed,
                                  depth + 1);
    }
    if (needed->kind == FREYA_BOUND_EXPR_TRAIT) {
        return satisfies_depth(checker, type, &needed->bound,
                               depth + 1);
    }
    /* Needed is a closed-set member: only the same member
       in the parameter's own bound implies it. */
    return own->kind == FREYA_BOUND_EXPR_TYPE && own->type != NULL &&
           needed->type != NULL &&
           freya_type_equal(own->type, needed->type);
}

static int bound_expr_satisfies(FreyaChecker *checker,
                                const FreyaType *type,
                                const FreyaBoundExpr *expr, int depth) {
    if (depth > 64 || expr == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_PARAM) {
        const FreyaTypeParam *param =
            freya_checker_find_type_param(checker, type->struct_name);
        if (param != NULL && param->bound_expr != NULL) {
            return bound_expr_implies(checker, type,
                                      param->bound_expr, expr,
                                      depth + 1);
        }
    }
    switch (expr->kind) {
    case FREYA_BOUND_EXPR_AND:
        return bound_expr_satisfies(checker, type, expr->left,
                                    depth + 1) &&
               bound_expr_satisfies(checker, type, expr->right,
                                    depth + 1);
    case FREYA_BOUND_EXPR_OR:
        return bound_expr_satisfies(checker, type, expr->left,
                                    depth + 1) ||
               bound_expr_satisfies(checker, type, expr->right,
                                    depth + 1);
    case FREYA_BOUND_EXPR_TRAIT:
        return satisfies_depth(checker, type, &expr->bound,
                               depth + 1);
    case FREYA_BOUND_EXPR_TYPE:
        if (type->kind == FREYA_TYPE_PARAM) {
            const FreyaTypeParam *param =
                freya_checker_find_type_param(checker,
                                             type->struct_name);
            if (param == NULL || param->bound_expr == NULL) {
                return 0;
            }
            return bound_expr_implies(checker, type,
                                      param->bound_expr, expr,
                                      depth + 1);
        }
        return expr->type != NULL &&
               freya_type_equal(type, expr->type);
    }
    return 0;
}

/* Clones a bound expression substituting type parameters in
   its trait arguments and closed-set members. */
static FreyaBoundExpr *substitute_bound_expr(
    FreyaChecker *checker, const FreyaBoundExpr *expr,
    const FreyaVec *params, const FreyaVec *args) {
    FreyaBoundExpr *result;
    if (expr == NULL) {
        return NULL;
    }
    result = (FreyaBoundExpr *)freya_arena_alloc(checker->arena,
                                                sizeof *result);
    *result = *expr;
    if (expr->kind == FREYA_BOUND_EXPR_TRAIT) {
        result->bound = substitute_bound(checker, &expr->bound,
                                         params, args);
    } else if (expr->kind == FREYA_BOUND_EXPR_TYPE &&
               expr->type != NULL) {
        result->type = freya_checker_substitute_type(
            checker, expr->type, params, args);
    } else if (expr->left != NULL) {
        result->left =
            substitute_bound_expr(checker, expr->left, params, args);
        result->right =
            substitute_bound_expr(checker, expr->right, params, args);
    }
    return result;
}

void freya_checker_bound_expr_name(const FreyaBoundExpr *expr, char *buffer,
                            size_t size) {
    size_t used = strlen(buffer);
    if (expr == NULL || used + 1 >= size) {
        return;
    }
    switch (expr->kind) {
    case FREYA_BOUND_EXPR_TRAIT: {
        char inner[192];
        bound_name(&expr->bound, inner, sizeof inner);
        snprintf(buffer + used, size - used, "%s", inner);
        break;
    }
    case FREYA_BOUND_EXPR_TYPE: {
        char inner[128];
        freya_type_name(expr->type, inner, sizeof inner);
        snprintf(buffer + used, size - used, "%s", inner);
        break;
    }
    case FREYA_BOUND_EXPR_AND:
    case FREYA_BOUND_EXPR_OR:
        snprintf(buffer + used, size - used, "(");
        freya_checker_bound_expr_name(expr->left, buffer, size);
        used = strlen(buffer);
        if (used + 1 < size) {
            snprintf(buffer + used, size - used, " %s ",
                     expr->kind == FREYA_BOUND_EXPR_AND ? "AND"
                                                        : "OR");
        }
        freya_checker_bound_expr_name(expr->right, buffer, size);
        used = strlen(buffer);
        if (used + 1 < size) {
            snprintf(buffer + used, size - used, ")");
        }
        break;
    }
}

static int satisfies_depth(FreyaChecker *checker, const FreyaType *type,
                           const FreyaBound *bound, int depth) {
    size_t i;
    size_t j;
    if (freya_checker_is_any_type_bound(checker, bound)) {
        return 1;
    }
    if (depth > 64 || bound->trait_name == NULL ||
        freya_checker_find_trait(checker, bound->trait_name) == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_PARAM) {
        const FreyaTypeParam *param =
            freya_checker_find_type_param(checker, type->struct_name);
        if (param == NULL) {
            return 0;
        }
        for (i = 0; i < param->bounds.count; i++) {
            const FreyaBound *have =
                (const FreyaBound *)freya_vec_get(&param->bounds, i);
            const FreyaTraitDecl *have_trait;
            FreyaVec closure;
            if (freya_checker_bound_equal(have, bound)) {
                return 1;
            }
            /* A bound implies its supertraits: T: Named also
               satisfies a Show bound when Named: Show. */
            have_trait =
                freya_checker_find_trait(checker, have->trait_name);
            freya_vec_init(&closure, sizeof(FreyaBound));
            freya_checker_trait_supertrait_bounds(
                checker, have_trait, &have->type_args, &closure);
            for (j = 0; j < closure.count; j++) {
                if (freya_checker_bound_equal(
                        (const FreyaBound *)freya_vec_get(&closure, j),
                        bound)) {
                    return 1;
                }
            }
        }
        return 0;
    }
    if (type->kind == FREYA_TYPE_DYNAMIC) {
        /* A trait object satisfies its own trait bound and every
           supertrait bound, so dynamic Iterator OF integer can instantiate
           I: Iterator OF integer; dispatch then goes through the
           vtable at the call sites the checker recorded. */
        FreyaBound have;
        FreyaVec closure;
        memset(&have, 0, sizeof have);
        have.trait_name = type->struct_name;
        have.type_args = type->type_args;
        if (freya_checker_bound_equal(&have, bound)) {
            return 1;
        }
        freya_vec_init(&closure, sizeof(FreyaBound));
        freya_checker_trait_supertrait_bounds(
            checker,
            freya_checker_find_trait(checker, type->struct_name),
            &type->type_args, &closure);
        for (i = 0; i < closure.count; i++) {
            if (freya_checker_bound_equal(
                    (const FreyaBound *)freya_vec_get(&closure, i),
                    bound)) {
                return 1;
            }
        }
        return 0;
    }
    if (strcmp(bound->trait_name, "Hash") == 0) {
        return freya_checker_type_is_hashable(checker, type);
    }
    if (!freya_checker_is_trait_receiver_type(type)) {
        return primitive_satisfies(type, bound->trait_name);
    }
    {
        FreyaVec trait_args;
        FreyaVec implement_args;
        const FreyaImplementDecl *implement =
            freya_checker_find_trait_implement_for(
                checker, type, bound->trait_name,
                &bound->type_args, &trait_args, &implement_args,
                NULL);
        if (implement == NULL ||
            trait_args.count != bound->type_args.count) {
            return primitive_satisfies(type, bound->trait_name);
        }
        for (i = 0; i < trait_args.count; i++) {
            if (!freya_type_equal(
                    *(FreyaType *const *)freya_vec_get(&trait_args, i),
                    *(FreyaType *const *)freya_vec_get(
                        &bound->type_args, i))) {
                return 0;
            }
        }
        /* The implement's own parameter bounds must hold for the
           unified arguments. */
        for (i = 0; i < implement->type_params.count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(
                    &implement->type_params, i);
            FreyaType *arg =
                *(FreyaType *const *)freya_vec_get(&implement_args, i);
            if (param->bound_expr != NULL) {
                FreyaBoundExpr *needed = substitute_bound_expr(
                    checker, param->bound_expr,
                    &implement->type_params, &implement_args);
                if (!bound_expr_satisfies(checker, arg, needed,
                                          depth + 1)) {
                    return primitive_satisfies(type,
                                               bound->trait_name);
                }
                continue;
            }
            for (j = 0; j < param->bounds.count; j++) {
                FreyaBound needed = substitute_bound(
                    checker,
                    (const FreyaBound *)freya_vec_get(&param->bounds, j),
                    &implement->type_params, &implement_args);
                if (!satisfies_depth(checker, arg, &needed,
                                     depth + 1)) {
                    return primitive_satisfies(type,
                                               bound->trait_name);
                }
            }
        }
        /* Every supertrait must also be implemented, with its
           arguments substituted from the bound arguments. */
        {
            const FreyaTraitDecl *trait = freya_checker_find_trait(
                checker, bound->trait_name);
            FreyaVec closure;
            freya_vec_init(&closure, sizeof(FreyaBound));
            freya_checker_trait_supertrait_bounds(
                checker, trait, &bound->type_args, &closure);
            for (i = 0; i < closure.count; i++) {
                if (!satisfies_depth(
                        checker, type,
                        (const FreyaBound *)freya_vec_get(&closure, i),
                        depth + 1)) {
                    return primitive_satisfies(type,
                                               bound->trait_name);
                }
            }
        }
        return 1;
    }
}

int freya_checker_type_satisfies(FreyaChecker *checker,
                                 const FreyaType *type,
                                 const FreyaBound *bound) {
    return satisfies_depth(checker, type, bound, 0);
}

/* Diagnoses every bound of params that the corresponding argument
   does not satisfy. Owner names the generic declaration. */
void freya_checker_check_bounds(FreyaChecker *checker,
                                const FreyaVec *params,
                                const FreyaVec *args, FreyaSpan span,
                                const char *owner) {
    size_t i;
    size_t j;
    if (params->count != args->count) {
        return;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        FreyaType *arg = *(FreyaType **)freya_vec_get(args, i);
        if (param->bound_expr != NULL) {
            FreyaBoundExpr *needed = substitute_bound_expr(
                checker, param->bound_expr, params, args);
            if (!bound_expr_satisfies(checker, arg, needed, 0)) {
                char type_buffer[160];
                char bound_buffer[256];
                bound_buffer[0] = '\0';
                freya_checker_bound_expr_name(needed, bound_buffer,
                                sizeof bound_buffer);
                freya_checker_diag(
                    checker, span, FREYA_DIAG_TYPE_BOUND,
                    "type %s does not satisfy bound %s required by "
                    "type parameter '%s' of '%s'",
                    freya_type_name(arg, type_buffer, sizeof type_buffer),
                    bound_buffer, param->name, owner);
            }
            continue;
        }
        for (j = 0; j < param->bounds.count; j++) {
            FreyaBound needed = substitute_bound(
                checker,
                (const FreyaBound *)freya_vec_get(&param->bounds, j),
                params, args);
            if (!freya_checker_type_satisfies(checker, arg, &needed)) {
                char type_buffer[160];
                char bound_buffer[192];
                freya_checker_diag(
                    checker, span, FREYA_DIAG_TYPE_BOUND,
                    "type %s does not satisfy bound %s required by "
                    "type parameter '%s' of '%s'",
                    freya_type_name(arg, type_buffer, sizeof type_buffer),
                    bound_name(&needed, bound_buffer, sizeof bound_buffer),
                    param->name, owner);
            }
        }
    }
}

int freya_checker_bounds_satisfied(FreyaChecker *checker,
                                   const FreyaVec *params,
                                   const FreyaVec *args) {
    size_t i;
    size_t j;
    if (params->count != args->count) {
        return 0;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        FreyaType *arg = *(FreyaType **)freya_vec_get(args, i);
        if (param->bound_expr != NULL) {
            FreyaBoundExpr *needed = substitute_bound_expr(
                checker, param->bound_expr, params, args);
            if (!bound_expr_satisfies(checker, arg, needed, 0)) {
                return 0;
            }
            continue;
        }
        for (j = 0; j < param->bounds.count; j++) {
            FreyaBound needed = substitute_bound(
                checker,
                (const FreyaBound *)freya_vec_get(&param->bounds, j),
                params, args);
            if (!freya_checker_type_satisfies(checker, arg, &needed)) {
                return 0;
            }
        }
    }
    return 1;
}

/* One trait leaf of a bound expression. A leaf naming a
   struct or enum type is a closed-set member and is
   reclassified in place; AnyType is accepted as the
   unconstrained bound. and_leaves collects the trait leaves
   joined by and at this level for duplicate detection. */
static void validate_bound_leaf(FreyaChecker *checker,
                                const FreyaTypeParam *param,
                                FreyaBoundExpr *expr,
                                FreyaVec *and_leaves) {
    FreyaBound *bound = &expr->bound;
    const FreyaTraitDecl *trait;
    size_t k;
    if (bound->trait_name != NULL &&
        strcmp(bound->trait_name, "Function") == 0) {
        freya_checker_diag(
            checker, bound->span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
            "'Function' is reserved for the function type "
            "Function(IMMUTABLE VALUE A) returns B and cannot name a trait");
        return;
    }
    if (freya_checker_is_any_type_bound(checker, bound)) {
        if (bound->module_alias != NULL) {
            /* Written typing::AnyType without the import: the
               loader left the qualifier unresolved. */
            freya_checker_diag(
                checker, bound->span, FREYA_DIAG_MODULE_NOT_FOUND,
                "unknown module '%s'; import it with 'FROM std "
                "IMPORT typing'",
                bound->module_alias);
        }
        if (bound->type_args.count != 0) {
            freya_checker_diag(
                checker, bound->span, FREYA_DIAG_TYPE_BOUND,
                "typing::AnyType takes no type arguments");
        }
        return;
    }
    if (bound->module_alias != NULL) {
        freya_checker_diag(checker, bound->span,
            FREYA_DIAG_MODULE_NOT_FOUND,
                           "unknown module '%s'",
                           bound->module_alias);
        return;
    }
    trait = freya_checker_find_trait(checker, bound->trait_name);
    if (trait == NULL) {
        const FreyaStructDecl *struct_decl =
            freya_checker_find_struct(checker, bound->trait_name);
        const FreyaEnumDecl *enum_decl =
            freya_checker_find_enum(checker, bound->trait_name);
        if (struct_decl != NULL || enum_decl != NULL) {
            /* A closed-set member: T: Vec or string. */
            FreyaType *type = freya_checker_make_type(
                checker,
                struct_decl != NULL ? FREYA_TYPE_STRUCT
                                    : FREYA_TYPE_ENUM,
                bound->span);
            type->struct_name = bound->trait_name;
            type->type_args = bound->type_args;
            expr->kind = FREYA_BOUND_EXPR_TYPE;
            expr->type = type;
            freya_checker_validate_type(checker, type, 0,
                                        "a bound type");
            return;
        }
        freya_checker_diag(checker, bound->span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE,
                           "unknown trait '%s' in bound on type "
                           "parameter '%s'",
                           bound->trait_name, param->name);
        return;
    }
    if (and_leaves != NULL) {
        for (k = 0; k < and_leaves->count; k++) {
            const FreyaBound *other =
                (const FreyaBound *)freya_vec_get(and_leaves, k);
            if (other->trait_name != NULL &&
                strcmp(other->trait_name, bound->trait_name) == 0 &&
                (freya_checker_bound_equal(other, bound) ||
                 !freya_checker_is_convert_trait_name(
                     bound->trait_name))) {
                /* Convert bounds for different targets are
                   distinct: AS states the target. */
                freya_checker_diag(
                    checker, bound->span, FREYA_DIAG_NAME_DUPLICATE,
                    "bound '%s' is declared twice on type "
                    "parameter '%s'",
                    bound->trait_name, param->name);
            }
        }
        FREYA_VEC_PUSH(checker->arena, and_leaves, FreyaBound,
                       *bound);
    }
    if (bound->type_args.count != trait->type_params.count) {
        freya_checker_diag(
            checker, bound->span, FREYA_DIAG_TYPE_BOUND,
            "TRAIT '%s' requires %zu type argument(s) in a bound, found %zu",
            trait->name, trait->type_params.count,
            bound->type_args.count);
    }
    for (k = 0; k < bound->type_args.count; k++) {
        freya_checker_validate_type(
            checker,
            *(FreyaType **)freya_vec_get(&bound->type_args, k), 0,
            "a bound type argument");
    }
    freya_checker_check_bounds(checker, &trait->type_params,
                               &bound->type_args, bound->span,
                               trait->name);
}

static void validate_bound_expr(FreyaChecker *checker,
                                const FreyaTypeParam *param,
                                FreyaBoundExpr *expr,
                                FreyaVec *and_leaves) {
    if (expr == NULL) {
        return;
    }
    switch (expr->kind) {
    case FREYA_BOUND_EXPR_TRAIT:
        validate_bound_leaf(checker, param, expr, and_leaves);
        break;
    case FREYA_BOUND_EXPR_TYPE:
        if (expr->type != NULL) {
            freya_checker_validate_type(checker, expr->type, 0,
                                        "a bound type");
        }
        break;
    case FREYA_BOUND_EXPR_AND:
        validate_bound_expr(checker, param, expr->left, and_leaves);
        validate_bound_expr(checker, param, expr->right, and_leaves);
        break;
    case FREYA_BOUND_EXPR_OR: {
        FreyaVec left_leaves;
        FreyaVec right_leaves;
        freya_vec_init(&left_leaves, sizeof(FreyaBound));
        freya_vec_init(&right_leaves, sizeof(FreyaBound));
        validate_bound_expr(checker, param, expr->left,
                            &left_leaves);
        validate_bound_expr(checker, param, expr->right,
                            &right_leaves);
        break;
    }
    }
}

/* Validates the bounds written on a parameter list: the trait
   exists, argument counts match, argument types are valid, and the
   trait's own parameter bounds hold for the bound arguments. The
   caller sets the type parameter context first. */
void freya_checker_validate_bounds(FreyaChecker *checker,
                                   const FreyaVec *params) {
    size_t i;
    if (params == NULL) {
        return;
    }
    for (i = 0; i < params->count; i++) {
        FreyaTypeParam *param =
            (FreyaTypeParam *)freya_vec_get(params, i);
        FreyaVec and_leaves;
        size_t j;
        freya_vec_init(&and_leaves, sizeof(FreyaBound));
        validate_bound_expr(checker, param, param->bound_expr,
                            &and_leaves);
        /* Drop guaranteed bounds that validation reclassified
           as closed-set members or recognized as AnyType
           under another import alias: they guarantee no
           trait capability. */
        {
            FreyaVec kept;
            freya_vec_init(&kept, sizeof(FreyaBound));
            for (j = 0; j < param->bounds.count; j++) {
                FreyaBound *bound =
                    (FreyaBound *)freya_vec_get(&param->bounds, j);
                if (freya_checker_is_any_type_bound(checker, bound) ||
                    (bound->module_alias == NULL &&
                     freya_checker_find_trait(checker,
                                              bound->trait_name) ==
                         NULL)) {
                    continue;
                }
                FREYA_VEC_PUSH(checker->arena, &kept, FreyaBound,
                               *bound);
            }
            param->bounds = kept;
        }
    }
}

static const FreyaFunction *find_trait_method_decl(
    const FreyaTraitDecl *trait, const char *name) {
    size_t i;
    for (i = 0; i < trait->methods.count; i++) {
        const FreyaFunction *method =
            (const FreyaFunction *)freya_vec_get(&trait->methods, i);
        if (strcmp(method->name, name) == 0) {
            return method;
        }
    }
    return NULL;
}

/* Finds a method of one named trait for a receiver: a bound on an
   abstract parameter, a trait implement for a structure,
   enumeration, or exact bare or SHARED container form, or a builtin
   trait method on a primitive. wanted_args, when given, selects
   the bound or implement with exactly those trait arguments:
   a parameter may be bounded by Convert OF integer and Convert
   OF string at once, and a receiver may implement both, so the
   AS target chooses. Without wanted_args, matches with
   different trait arguments set ambiguous_out. */
int freya_checker_find_trait_method_in_for(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *trait_name, const char *method_name,
    const FreyaVec *wanted_args, FreyaTraitMethodMatch *out,
    int *ambiguous_out) {
    const FreyaTraitDecl *trait =
        freya_checker_find_trait(checker, trait_name);
    const FreyaFunction *method;
    size_t i;
    if (ambiguous_out != NULL) {
        *ambiguous_out = 0;
    }
    if (trait == NULL) {
        return 0;
    }
    method = find_trait_method_decl(trait, method_name);
    if (method == NULL) {
        return 0;
    }
    memset(out, 0, sizeof *out);
    out->trait = trait;
    out->method = method;
    freya_vec_init(&out->trait_args, sizeof(FreyaType *));
    freya_vec_init(&out->implement_args, sizeof(FreyaType *));
    if (receiver->kind == FREYA_TYPE_PARAM) {
        const FreyaTypeParam *param =
            freya_checker_find_type_param(checker,
                                         receiver->struct_name);
        int found = 0;
        if (param == NULL) {
            return 0;
        }
        for (i = 0; i < param->bounds.count; i++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&param->bounds, i);
            FreyaVec closure;
            size_t j;
            /* The bound itself, then every supertrait bound it
               implies: a bound trait may reach the wanted trait
               through its supertraits, with the arguments
               substituted. */
            freya_vec_init(&closure, sizeof(FreyaBound));
            FREYA_VEC_PUSH(checker->arena, &closure, FreyaBound,
                           *bound);
            freya_checker_trait_supertrait_bounds(
                checker,
                freya_checker_find_trait(checker,
                                         bound->trait_name),
                &bound->type_args, &closure);
            for (j = 0; j < closure.count; j++) {
                const FreyaBound *matched =
                    (const FreyaBound *)freya_vec_get(&closure, j);
                if (matched->trait_name == NULL ||
                    strcmp(matched->trait_name, trait_name) != 0) {
                    continue;
                }
                if (wanted_args != NULL &&
                    !trait_args_equal(&matched->type_args,
                                      wanted_args)) {
                    continue;
                }
                if (!found) {
                    size_t k;
                    for (k = 0; k < matched->type_args.count; k++) {
                        FREYA_VEC_PUSH(
                            checker->arena, &out->trait_args,
                            FreyaType *,
                            *(FreyaType **)freya_vec_get(
                                &matched->type_args, k));
                    }
                    found = 1;
                } else if (ambiguous_out != NULL &&
                           !trait_args_equal(&matched->type_args,
                                             &out->trait_args)) {
                    *ambiguous_out = 1;
                }
            }
        }
        return found;
    }
    if (freya_checker_is_trait_receiver_type(receiver)) {
        out->implement = freya_checker_find_trait_implement_for(
            checker, receiver, trait_name, wanted_args,
            &out->trait_args, &out->implement_args, ambiguous_out);
        if (out->implement == NULL) {
            return primitive_satisfies(receiver, trait_name);
        }
        for (i = 0; i < out->implement->methods.count; i++) {
            const FreyaFunction *candidate =
                (const FreyaFunction *)freya_vec_get(
                    &out->implement->methods, i);
            if (strcmp(candidate->name, method_name) == 0) {
                out->implement_method = candidate;
                break;
            }
        }
        return 1;
    }
    return primitive_satisfies(receiver, trait_name);
}

int freya_checker_find_trait_method_in(FreyaChecker *checker,
                                       const FreyaType *receiver,
                                       const char *trait_name,
                                       const char *method_name,
                                       FreyaTraitMethodMatch *out) {
    return freya_checker_find_trait_method_in_for(
        checker, receiver, trait_name, method_name, NULL, out,
        NULL);
}

/* Finds a trait method by name across every trait available on the
   receiver. Sets ambiguous_out when two traits provide it. */
int freya_checker_find_trait_method(FreyaChecker *checker,
                                    const FreyaType *receiver,
                                    const char *method_name,
                                    FreyaTraitMethodMatch *out,
                                    int *ambiguous_out) {
    size_t i;
    int found = 0;
    *ambiguous_out = 0;
    if (receiver->kind == FREYA_TYPE_PARAM) {
        const FreyaTypeParam *param =
            freya_checker_find_type_param(checker, receiver->struct_name);
        if (param == NULL) {
            return 0;
        }
        for (i = 0; i < param->bounds.count; i++) {
            const FreyaBound *bound =
                (const FreyaBound *)freya_vec_get(&param->bounds, i);
            FreyaTraitMethodMatch candidate;
            /* Search the bound trait and each of its supertraits;
               the same declaring trait reached twice (T: Named +
               Show where Named: Show) is one provider. */
            {
                FreyaVec closure;
                size_t k;
                freya_vec_init(&closure, sizeof(FreyaBound));
                FREYA_VEC_PUSH(checker->arena, &closure, FreyaBound,
                               *bound);
                freya_checker_trait_supertrait_bounds(
                    checker,
                    freya_checker_find_trait(checker,
                                             bound->trait_name),
                    &bound->type_args, &closure);
                for (k = 0; k < closure.count; k++) {
                    const FreyaBound *each =
                        (const FreyaBound *)freya_vec_get(&closure, k);
                    int candidate_ambiguous = 0;
                    if (!freya_checker_find_trait_method_in_for(
                            checker, receiver, each->trait_name,
                            method_name, NULL, &candidate,
                            &candidate_ambiguous)) {
                        continue;
                    }
                    if (candidate_ambiguous) {
                        *ambiguous_out = 1;
                    }
                    if (found &&
                        (out->trait != candidate.trait ||
                         !trait_args_equal(&out->trait_args,
                                           &candidate.trait_args))) {
                        *ambiguous_out = 1;
                    } else if (!found) {
                        *out = candidate;
                        found = 1;
                    }
                }
            }
        }
        return found;
    }
    if (freya_checker_is_trait_receiver_type(receiver)) {
        for (i = 0; i < checker->program->implement_blocks.count; i++) {
            const FreyaImplementDecl *implement =
                (const FreyaImplementDecl *)freya_vec_get(
                    &checker->program->implement_blocks, i);
            FreyaTraitMethodMatch candidate;
            size_t j;
            int already = 0;
            if (implement->trait_name == NULL) {
                continue;
            }
            for (j = 0; j < i; j++) {
                const FreyaImplementDecl *earlier =
                    (const FreyaImplementDecl *)freya_vec_get(
                        &checker->program->implement_blocks, j);
                /* One candidate per trait: find_trait_method_in
                   resolves the implement for this receiver, so a second
                   implement of the same trait for another receiver must
                   not count as another provider. */
                if (earlier->trait_name != NULL &&
                    strcmp(earlier->trait_name, implement->trait_name) == 0) {
                    already = 1;
                }
            }
            if (already) {
                continue;
            }
            {
                int candidate_ambiguous = 0;
                if (freya_checker_find_trait_method_in_for(
                        checker, receiver, implement->trait_name,
                        method_name, NULL, &candidate,
                        &candidate_ambiguous)) {
                    if (candidate_ambiguous) {
                        *ambiguous_out = 1;
                    }
                    if (found) {
                        *ambiguous_out = 1;
                    } else {
                        *out = candidate;
                        found = 1;
                    }
                }
            }
        }
        if (receiver->kind == FREYA_TYPE_STRUCT ||
            receiver->kind == FREYA_TYPE_ENUM) {
            return found;
        }
    }
    {
        static const char *const builtin_traits[] = {
            "Add", "Sub", "Mul", "Div", "Mod", "Neg", "Eq", "Ord",
        };
        for (i = 0;
             i < sizeof builtin_traits / sizeof builtin_traits[0]; i++) {
            FreyaTraitMethodMatch candidate;
            if (found && out->trait != NULL &&
                strcmp(out->trait->name, builtin_traits[i]) == 0) {
                continue;
            }
            if (freya_checker_find_trait_method_in(
                    checker, receiver, builtin_traits[i], method_name,
                    &candidate)) {
                if (found) {
                    *ambiguous_out = 1;
                } else {
                    *out = candidate;
                    found = 1;
                }
            }
        }
        return found;
    }
}

/* Records trait dispatch on an expression: the trait always, and
   for a concrete receiver the lowered function name and implement type
   arguments. An abstract receiver keeps resolved_name NULL for the
   monomorphizer. */
void freya_checker_annotate_trait_dispatch(
    FreyaChecker *checker, FreyaExpr *expr,
    const FreyaTraitMethodMatch *match, const FreyaType *receiver,
    const char *method_name) {
    expr->trait_name = match->trait->name;
    if (match->implement == NULL &&
        strcmp(method_name, "convert") == 0 &&
        freya_checker_is_convert_trait_name(match->trait->name) &&
        match->trait_args.count == 1 &&
        expr->kind != FREYA_EXPR_CONVERT) {
        /* An abstract convert call records its target where an
           AS conversion records its own, so the monomorphizer
           can select the implement for that target when the
           concrete receiver converts to several. */
        expr->convert_type =
            *(FreyaType **)freya_vec_get(&match->trait_args, 0);
    }
    if (match->implement != NULL) {
        char receiver_name[512];
        char buffer[1536];
        size_t i;
        freya_type_mangled_name(match->implement->receiver, receiver_name,
                                sizeof receiver_name);
        if (strcmp(method_name, "convert") == 0 &&
            match->trait_args.count == 1) {
            /* Convert OF Target: the target is part of the
               lowered name, matching monomorphize lowering. */
            char target_name[512];
            freya_type_mangled_name(
                *(FreyaType **)freya_vec_get(
                    &match->implement->trait_args, 0),
                target_name, sizeof target_name);
            snprintf(buffer, sizeof buffer, "%s.%s.convert OF %s",
                     receiver_name, match->trait->name, target_name);
        } else {
            snprintf(buffer, sizeof buffer, "%s.%s.%s", receiver_name,
                     match->trait->name, method_name);
        }
        expr->resolved_name = freya_arena_strdup(checker->arena, buffer);
        (void)receiver;
        expr->type_args.count = 0;
        for (i = 0; i < match->implement_args.count; i++) {
            FREYA_VEC_PUSH(
                checker->arena, &expr->type_args, FreyaType *,
                *(FreyaType **)freya_vec_get(&match->implement_args,
                                             i));
        }
    }
}

/* Substituted trait signature parameters: Self becomes the
   receiver type and trait parameters become the trait arguments. */
FreyaVec freya_checker_trait_signature_params(FreyaChecker *checker,
                                   const FreyaTraitMethodMatch *match,
                                   FreyaType *receiver) {
    FreyaVec params;
    FreyaVec names;
    FreyaVec args;
    FreyaTypeParam self_param;
    size_t i;
    freya_vec_init(&params, sizeof(FreyaParam));
    freya_vec_init(&names, sizeof(FreyaTypeParam));
    freya_vec_init(&args, sizeof(FreyaType *));
    memset(&self_param, 0, sizeof self_param);
    self_param.name = "SELF";
    freya_vec_init(&self_param.bounds, sizeof(FreyaBound));
    FREYA_VEC_PUSH(checker->arena, &names, FreyaTypeParam, self_param);
    FREYA_VEC_PUSH(checker->arena, &args, FreyaType *, receiver);
    for (i = 0; i < match->trait->type_params.count &&
                i < match->trait_args.count;
         i++) {
        FREYA_VEC_PUSH(checker->arena, &names, FreyaTypeParam,
                       *(FreyaTypeParam *)freya_vec_get(
                           &match->trait->type_params, i));
        FREYA_VEC_PUSH(checker->arena, &args, FreyaType *,
                       *(FreyaType **)freya_vec_get(&match->trait_args,
                                                    i));
    }
    for (i = 0; i < match->method->params.count; i++) {
        FreyaParam param = *(FreyaParam *)freya_vec_get(
            &match->method->params, i);
        param.type = freya_checker_substitute_type(checker, param.type,
                                                   &names, &args);
        param.default_value = NULL;
        param.is_variadic = 0;
        FREYA_VEC_PUSH(checker->arena, &params, FreyaParam, param);
    }
    return params;
}

FreyaType *freya_checker_substitute_trait_type(
    FreyaChecker *checker, const FreyaTraitMethodMatch *match,
    FreyaType *receiver, const FreyaType *type) {
    FreyaVec names;
    FreyaVec args;
    FreyaTypeParam self_param;
    size_t i;
    freya_vec_init(&names, sizeof(FreyaTypeParam));
    freya_vec_init(&args, sizeof(FreyaType *));
    memset(&self_param, 0, sizeof self_param);
    self_param.name = "SELF";
    freya_vec_init(&self_param.bounds, sizeof(FreyaBound));
    FREYA_VEC_PUSH(checker->arena, &names, FreyaTypeParam, self_param);
    FREYA_VEC_PUSH(checker->arena, &args, FreyaType *, receiver);
    for (i = 0; i < match->trait->type_params.count &&
                i < match->trait_args.count;
         i++) {
        FREYA_VEC_PUSH(checker->arena, &names, FreyaTypeParam,
                       *(FreyaTypeParam *)freya_vec_get(
                           &match->trait->type_params, i));
        FREYA_VEC_PUSH(checker->arena, &args, FreyaType *,
                       *(FreyaType **)freya_vec_get(&match->trait_args,
                                                    i));
    }
    return freya_checker_substitute_type(checker, type, &names, &args);
}

/* Checks a trait method call: arguments against the substituted
   trait signature, mutable variable self against the receiver variable, and
   dispatch annotation. */
FreyaType *freya_checker_check_trait_method_call(
    FreyaChecker *checker, FreyaExpr *expr, FreyaType *receiver,
    const FreyaTraitMethodMatch *match) {
    FreyaVec params;
    FreyaVec empty_params;
    FreyaVec empty_args;
    size_t i;
    if (expr->type_args.count > 0) {
        freya_checker_diag(checker, expr->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                           "trait method '%s' takes no explicit type arguments",
                           expr->text);
        for (i = 0; i < expr->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        expr->type_args.count = 0;
    }
    if (match->method->params.count > 0) {
        freya_checker_check_receiver_mode(
            checker, expr,
            (const FreyaParam *)freya_vec_get(&match->method->params,
                                              0),
            expr->text, 0);
    }
    expr->is_reference_result = match->method->return_is_reference;
    expr->callee_function =
        match->implement_method != NULL ? match->implement_method
                                   : match->method;
    freya_checker_annotation_use_site(
        checker, expr->span,
        &expr->callee_function->annotations, "METHOD",
        expr->text, NULL);
    if (match->implement_method != NULL) {
        freya_checker_annotation_use_site(
            checker, expr->span, &match->method->annotations,
            "METHOD", expr->text, NULL);
    }
    params = freya_checker_trait_signature_params(checker, match,
                                                  receiver);
    freya_vec_init(&empty_params, sizeof(FreyaTypeParam));
    freya_vec_init(&empty_args, sizeof(FreyaType *));
    freya_checker_normalize_args(checker, expr, &params, 1,
                                 &empty_params, &empty_args, "method",
                                 expr->text, 0);
    freya_checker_annotate_trait_dispatch(checker, expr, match, receiver,
                                          expr->text);
    return freya_checker_substitute_trait_type(
        checker, match, receiver, match->method->return_type);
}

/* Operator overload mapping: the builtin trait and method an
   operator dispatches to on a user type. */
int freya_checker_operator_trait(FreyaOp op, const char **trait_out,
                                 const char **method_out) {
    switch (op) {
    case FREYA_OP_ADD: *trait_out = "Add"; *method_out = "add"; return 1;
    case FREYA_OP_SUB: *trait_out = "Sub"; *method_out = "sub"; return 1;
    case FREYA_OP_MUL: *trait_out = "Mul"; *method_out = "mul"; return 1;
    case FREYA_OP_DIV: *trait_out = "Div"; *method_out = "DIV"; return 1;
    case FREYA_OP_MOD: *trait_out = "Mod"; *method_out = "mod"; return 1;
    case FREYA_OP_EQ:
    case FREYA_OP_NE: *trait_out = "Eq"; *method_out = "eq"; return 1;
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE: *trait_out = "Ord"; *method_out = "cmp"; return 1;
    case FREYA_OP_NEG: *trait_out = "Neg"; *method_out = "neg"; return 1;
    default: return 0;
    }
}
