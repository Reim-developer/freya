#include "checker/internal.h"

/* Explicit function overloading.
 *
 * A set is every free function sharing one qualified name, or
 * every inherent method sharing one receiver type, name, and
 * static/instance category, where at least one member carries
 * the overload marker. Validation runs after the ordinary
 * signature phases and before bodies are checked: it reports
 * the set rules (at least two members, every member marked,
 * one visibility, one module, pairwise distinct parameter
 * types, and the excluded generic/default/variadic/
 * constructor/trait/extern forms) and then rewrites each
 * member name to its internal mangled name, the source name
 * plus the parameter types. Call checking resolves a call to
 * one member and rewrites the call to that member's mangled
 * name, so the compiler, monomorphizer, JIT
 * need no overload logic of their own and resolve identically
 * by construction.
 *
 * Resolution is exact: an argument applies to a parameter of
 * the same type, or by the one implicit coercion the language
 * has, to a dynamic Trait parameter. A candidate whose arguments
 * are all exact beats one that needs a coercion; candidates
 * that neither dominate nor are dominated (two dynamic coercions,
 * or exact-plus-coercion in opposite positions) are an
 * ambiguous call listing the candidates. There is no numeric
 * conversion and the return type never selects a member. */

const char *freya_checker_function_display_name(
    const FreyaFunction *function) {
    return function->overload_name != NULL ? function->overload_name
                                           : function->name;
}

static size_t param_offset(const FreyaFunction *function,
                           const FreyaImplementDecl *implement) {
    if (implement == NULL || function->is_static ||
        function->params.count == 0) {
        return 0;
    }
    return 1; /* self is part of the receiver, not the signature */
}

static const FreyaParam *param_at(const FreyaFunction *function,
                                  size_t index) {
    return (const FreyaParam *)freya_vec_get(&function->params,
                                             index);
}

/* "render(value: integer) returns string" for candidate listings. The
   receiver self parameter is not shown for methods. */
static const char *signature_text(FreyaChecker *checker,
                                  const FreyaFunction *function,
                                  const FreyaImplementDecl *implement) {
    FreyaVec text;
    size_t offset = param_offset(function, implement);
    size_t i;
    const char *name = freya_checker_function_display_name(function);
    char buffer[256];
    freya_vec_init(&text, sizeof(char));
    freya_vec_append(checker->arena, &text, name, strlen(name));
    freya_vec_append(checker->arena, &text, "(", 1);
    for (i = offset; i < function->params.count; i++) {
        const FreyaParam *param = param_at(function, i);
        if (i > offset) {
            freya_vec_append(checker->arena, &text, ", ", 2);
        }
        if (param->is_reference) {
            const char *prefix = param->is_mutable
                                     ? "mutable reference "
                                     : "reference ";
            freya_vec_append(checker->arena, &text, prefix,
                             strlen(prefix));
        }
        freya_vec_append(checker->arena, &text, param->name,
                         strlen(param->name));
        freya_vec_append(checker->arena, &text, ": ", 2);
        freya_type_name(param->type, buffer, sizeof buffer);
        freya_vec_append(checker->arena, &text, buffer,
                         strlen(buffer));
    }
    freya_vec_append(checker->arena, &text,
                     function->return_is_reference
                         ? ") returns reference "
                         : ") returns ",
                     function->return_is_reference ? 15 : 5);
    freya_type_name(function->return_type, buffer, sizeof buffer);
    freya_vec_append(checker->arena, &text, buffer, strlen(buffer));
    FREYA_VEC_PUSH(checker->arena, &text, char, '\0');
    return (const char *)text.items;
}

static int same_module_name(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return a == b;
    }
    return strcmp(a, b) == 0;
}

static int signatures_equal(const FreyaFunction *a,
                            const FreyaImplementDecl *a_implement,
                            const FreyaFunction *b,
                            const FreyaImplementDecl *b_implement) {
    size_t a_offset = param_offset(a, a_implement);
    size_t b_offset = param_offset(b, b_implement);
    size_t i;
    if (a->params.count - a_offset != b->params.count - b_offset) {
        return 0;
    }
    for (i = 0; i < a->params.count - a_offset; i++) {
        const FreyaType *a_type = param_at(a, a_offset + i)->type;
        const FreyaType *b_type = param_at(b, b_offset + i)->type;
        if (a_type == NULL || b_type == NULL ||
            !freya_type_equal(a_type, b_type)) {
            return 0;
        }
    }
    return 1;
}

/* One declaration in a set group. */
typedef struct {
    FreyaFunction *function;
    const FreyaImplementDecl *implement; /* NULL for a free function */
} SetMember;

static void validate_set(FreyaChecker *checker, const char *name,
                         const FreyaVec *members) {
    size_t i;
    size_t j;
    size_t overload_count = 0;
    const SetMember *first_overload = NULL;
    int has_plain = 0;
    for (i = 0; i < members->count; i++) {
        const SetMember *member =
            (const SetMember *)freya_vec_get(members, i);
        if (member->function->is_overload) {
            overload_count++;
            if (first_overload == NULL) {
                first_overload = member;
            }
        } else {
            has_plain = 1;
        }
    }
    if (overload_count == 0) {
        return;
    }
    for (i = 0; i < members->count; i++) {
        const SetMember *member =
            (const SetMember *)freya_vec_get(members, i);
        if (member->implement == NULL) {
            FREYA_VEC_PUSH(checker->arena,
                           &checker->overload_functions,
                           FreyaFunction *, member->function);
        } else {
            FreyaOverloadCandidate candidate;
            candidate.function = member->function;
            candidate.implement = member->implement;
            FREYA_VEC_PUSH(checker->arena,
                           &checker->overload_methods,
                           FreyaOverloadCandidate, candidate);
        }
    }
    for (i = 0; i < members->count; i++) {
        const SetMember *member =
            (const SetMember *)freya_vec_get(members, i);
        FreyaFunction *function = member->function;
        checker->diags->current_file = function->file;
        if (!function->is_overload) {
            freya_checker_diag(
                checker, function->span,
                FREYA_DIAG_OVERLOAD_INVALID,
                "'%s' shares its name with an overload set; "
                "every member of an overload set must carry "
                "the 'overload' marker",
                name);
            continue;
        }
        if (overload_count < 2 && !has_plain) {
            freya_checker_diag(
                checker, function->span,
                FREYA_DIAG_OVERLOAD_INVALID,
                "overload '%s' has no partner; an overload "
                "set declares at least two members with "
                "distinct parameter types in the same module",
                name);
        }
        if (member != first_overload &&
            function->is_pub != first_overload->function->is_pub) {
            freya_checker_diag(
                checker, function->span,
                FREYA_DIAG_OVERLOAD_INVALID,
                "every member of overload set '%s' must "
                "declare the same visibility",
                name);
        }
        if (member != first_overload &&
            !same_module_name(
                function->module_name,
                first_overload->function->module_name)) {
            freya_checker_diag(
                checker, function->span,
                FREYA_DIAG_OVERLOAD_INVALID,
                "overload set '%s' is declared in more than "
                "one module; a set is declared in one module "
                "and no other module extends it",
                name);
        }
        for (j = 0; j < i; j++) {
            const SetMember *other =
                (const SetMember *)freya_vec_get(members, j);
            if (!other->function->is_overload) {
                continue;
            }
            if (signatures_equal(function, member->implement,
                                 other->function, other->implement)) {
                freya_checker_diag(
                    checker, function->span,
                    FREYA_DIAG_OVERLOAD_INVALID,
                    "overload member '%s' duplicates the "
                    "parameter types of another member; "
                    "reference mode, parameter names, and the "
                    "return type do not distinguish overload "
                    "members",
                    signature_text(checker, function,
                                   member->implement));
                break;
            }
        }
    }
}

static void validate_excluded(FreyaChecker *checker,
                              FreyaFunction *function,
                              const FreyaImplementDecl *implement,
                              const FreyaTraitDecl *trait) {
    size_t i;
    if (!function->is_overload) {
        return;
    }
    checker->diags->current_file = function->file;
    if (trait != NULL) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "trait method '%s' cannot be "
                           "overloaded; a trait declares one "
                           "method of each name",
                           function->name);
    } else if (implement != NULL && implement->trait_name != NULL) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "method '%s' implements a trait and "
                           "cannot be overloaded",
                           function->name);
    }
    if (function->is_constructor) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "a constructor cannot be overloaded; "
                           "declare one constructor");
    }
    if (function->is_property || function->is_property_setter) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "property '%s' cannot be overloaded",
                           function->name);
    }
    if (function->is_foreign) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "unsafe foreign function '%s' cannot "
                           "be overloaded; the C symbol is one "
                           "concrete signature",
                           function->name);
    }
    if (function->is_native) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "native function '%s' cannot be "
                           "overloaded; the registration name "
                           "is one concrete signature",
                           function->name);
    }
    if (function->type_params.count > 0 ||
        (implement != NULL && implement->type_params.count > 0)) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "generic function or method '%s' "
                           "cannot be overloaded",
                           function->name);
    }
    if (implement == NULL && trait == NULL &&
        strcmp(function->name, "main") == 0) {
        freya_checker_diag(checker, function->span,
                           FREYA_DIAG_OVERLOAD_INVALID,
                           "main cannot be overloaded; declare "
                           "one entry point");
    }
    for (i = 0; i < function->params.count; i++) {
        const FreyaParam *param = param_at(function, i);
        if (param->default_value != NULL) {
            freya_checker_diag(checker, param->span,
                               FREYA_DIAG_OVERLOAD_INVALID,
                               "overload member '%s' cannot "
                               "declare a default value for "
                               "parameter '%s'",
                               function->name, param->name);
        }
        if (param->is_variadic) {
            freya_checker_diag(checker, param->span,
                               FREYA_DIAG_OVERLOAD_INVALID,
                               "overload member '%s' cannot "
                               "declare variadic parameter '%s'",
                               function->name, param->name);
        }
    }
}

/* Internal name: source name, a static marker for static
   methods (an instance set and a static set of one name are
   distinct sets whose lowered names would otherwise
   collide), then each parameter type in mangled form. */
static const char *mangled_name(FreyaChecker *checker,
                                const FreyaFunction *function,
                                const FreyaImplementDecl *implement) {
    FreyaVec text;
    size_t offset = param_offset(function, implement);
    size_t i;
    freya_vec_init(&text, sizeof(char));
    freya_vec_append(checker->arena, &text, function->name,
                     strlen(function->name));
    if (implement != NULL && function->is_static) {
        freya_vec_append(checker->arena, &text, "$static", 7);
    }
    for (i = offset; i < function->params.count; i++) {
        char buffer[512];
        const FreyaParam *param = param_at(function, i);
        freya_vec_append(checker->arena, &text, "$", 1);
        if (param->type != NULL) {
            freya_type_mangled_name(param->type, buffer,
                                    sizeof buffer);
            freya_vec_append(checker->arena, &text, buffer,
                             strlen(buffer));
        }
    }
    if (function->params.count == offset) {
        freya_vec_append(checker->arena, &text, "$", 1);
    }
    FREYA_VEC_PUSH(checker->arena, &text, char, '\0');
    return (const char *)text.items;
}

void freya_checker_validate_overloads(FreyaChecker *checker) {
    size_t i;
    size_t j;
    freya_vec_init(&checker->overload_functions,
                   sizeof(FreyaFunction *));
    freya_vec_init(&checker->overload_methods,
                   sizeof(FreyaOverloadCandidate));
    /* Excluded forms first, in declaration order. */
    for (i = 0; i < checker->program->functions.count; i++) {
        validate_excluded(
            checker,
            (FreyaFunction *)freya_vec_get(
                &checker->program->functions, i),
            NULL, NULL);
    }
    for (i = 0; i < checker->program->traits.count; i++) {
        FreyaTraitDecl *trait = (FreyaTraitDecl *)freya_vec_get(
            &checker->program->traits, i);
        for (j = 0; j < trait->methods.count; j++) {
            validate_excluded(checker,
                              (FreyaFunction *)freya_vec_get(
                                  &trait->methods, j),
                              NULL, trait);
        }
    }
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement = (FreyaImplementDecl *)freya_vec_get(
            &checker->program->implement_blocks, i);
        for (j = 0; j < implement->methods.count; j++) {
            validate_excluded(checker,
                              (FreyaFunction *)freya_vec_get(
                                  &implement->methods, j),
                              implement, NULL);
        }
    }
    /* Free-function sets, grouped by qualified name. The
       first member of each name drives its group; groups are
       small and names are indexed by the ordinary duplicate
       machinery, so grouping scans only same-name members
       after a first-occurrence test. */
    for (i = 0; i < checker->program->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &checker->program->functions, i);
        FreyaVec members;
        int first = 1;
        for (j = 0; j < i; j++) {
            const FreyaFunction *other =
                (const FreyaFunction *)freya_vec_get(
                    &checker->program->functions, j);
            if (strcmp(other->name, function->name) == 0) {
                first = 0;
                break;
            }
        }
        if (!first) {
            continue;
        }
        freya_vec_init(&members, sizeof(SetMember));
        for (j = i; j < checker->program->functions.count; j++) {
            FreyaFunction *candidate =
                (FreyaFunction *)freya_vec_get(
                    &checker->program->functions, j);
            if (strcmp(candidate->name, function->name) == 0) {
                SetMember member;
                member.function = candidate;
                member.implement = NULL;
                FREYA_VEC_PUSH(checker->arena, &members,
                               SetMember, member);
            }
        }
        validate_set(checker, function->name, &members);
    }
    /* Inherent method sets, grouped by receiver type, name,
       and static category across every inherent implement. */
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement = (FreyaImplementDecl *)freya_vec_get(
            &checker->program->implement_blocks, i);
        if (implement->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                &implement->methods, j);
            FreyaVec members;
            size_t a;
            size_t b;
            int first = 1;
            for (a = 0; a < i && first; a++) {
                const FreyaImplementDecl *other_implement =
                    (const FreyaImplementDecl *)freya_vec_get(
                        &checker->program->implement_blocks, a);
                if (other_implement->trait_name != NULL ||
                    !freya_type_equal(other_implement->receiver,
                                      implement->receiver)) {
                    continue;
                }
                for (b = 0; b < other_implement->methods.count; b++) {
                    const FreyaFunction *other =
                        (const FreyaFunction *)freya_vec_get(
                            &other_implement->methods, b);
                    if (strcmp(other->name, method->name) == 0 &&
                        other->is_static == method->is_static) {
                        first = 0;
                        break;
                    }
                }
            }
            for (b = 0; b < j && first; b++) {
                const FreyaFunction *other =
                    (const FreyaFunction *)freya_vec_get(
                        &implement->methods, b);
                if (strcmp(other->name, method->name) == 0 &&
                    other->is_static == method->is_static) {
                    first = 0;
                }
            }
            if (!first) {
                continue;
            }
            freya_vec_init(&members, sizeof(SetMember));
            for (a = i; a < checker->program->implement_blocks.count; a++) {
                FreyaImplementDecl *candidate_implement =
                    (FreyaImplementDecl *)freya_vec_get(
                        &checker->program->implement_blocks, a);
                if (candidate_implement->trait_name != NULL ||
                    !freya_type_equal(candidate_implement->receiver,
                                      implement->receiver)) {
                    continue;
                }
                for (b = 0; b < candidate_implement->methods.count;
                     b++) {
                    FreyaFunction *candidate =
                        (FreyaFunction *)freya_vec_get(
                            &candidate_implement->methods, b);
                    if (strcmp(candidate->name, method->name) ==
                            0 &&
                        candidate->is_static ==
                            method->is_static) {
                        SetMember member;
                        member.function = candidate;
                        member.implement = candidate_implement;
                        FREYA_VEC_PUSH(checker->arena, &members,
                                       SetMember, member);
                    }
                }
            }
            validate_set(checker, method->name, &members);
        }
    }
    /* A plain method on a generic receiver pattern shares
       its name with a concrete overload set on an
       instantiation of that receiver: calls on the
       instantiation would silently lose the plain member,
       so the mixed set is diagnosed at the plain member. */
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement = (FreyaImplementDecl *)freya_vec_get(
            &checker->program->implement_blocks, i);
        if (implement->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                &implement->methods, j);
            size_t a;
            size_t b;
            if (method->is_overload) {
                continue;
            }
            for (a = 0; a < checker->program->implement_blocks.count; a++) {
                const FreyaImplementDecl *other_implement =
                    (const FreyaImplementDecl *)freya_vec_get(
                        &checker->program->implement_blocks, a);
                if (other_implement->trait_name != NULL ||
                    other_implement->receiver->kind !=
                        implement->receiver->kind ||
                    other_implement->receiver->struct_name == NULL ||
                    implement->receiver->struct_name == NULL ||
                    strcmp(other_implement->receiver->struct_name,
                           implement->receiver->struct_name) != 0 ||
                    other_implement->receiver->type_args.count !=
                        implement->receiver->type_args.count ||
                    freya_type_equal(other_implement->receiver,
                                     implement->receiver)) {
                    continue;
                }
                for (b = 0; b < other_implement->methods.count; b++) {
                    const FreyaFunction *other =
                        (const FreyaFunction *)freya_vec_get(
                            &other_implement->methods, b);
                    if (other->is_overload &&
                        strcmp(other->name, method->name) == 0 &&
                        other->is_static == method->is_static) {
                        checker->diags->current_file =
                            method->file;
                        freya_checker_diag(
                            checker, method->span,
                            FREYA_DIAG_OVERLOAD_INVALID,
                            "'%s' shares its name with an "
                            "overload set on an instantiation "
                            "of its receiver; every member of "
                            "an overload set must carry the "
                            "'overload' marker",
                            method->name);
                        a = checker->program->implement_blocks.count;
                        break;
                    }
                }
            }
        }
    }
    /* Mangle every overload member that later phases resolve
       by name. Trait and trait-implement methods keep their name:
       trait conformance matching is by name and the excluded
       diagnostic already rejects the set. Constructors and
       properties likewise keep theirs. */
    for (i = 0; i < checker->program->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &checker->program->functions, i);
        if (function->is_overload &&
            function->overload_name == NULL) {
            function->overload_name = function->name;
            function->name =
                mangled_name(checker, function, NULL);
        }
    }
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement = (FreyaImplementDecl *)freya_vec_get(
            &checker->program->implement_blocks, i);
        if (implement->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                &implement->methods, j);
            if (method->is_overload &&
                method->overload_name == NULL &&
                !method->is_constructor && !method->is_property &&
                !method->is_property_setter) {
                method->overload_name = method->name;
                method->name = mangled_name(checker, method, implement);
            }
        }
    }
    checker->diags->current_file = NULL;
}

/* Collects the free-function set for a qualified name into
   out (FreyaOverloadCandidate). Returns the member count;
   zero when the name is not an overload set. A plain member
   of a mixed set is included so calls resolve to it without
   a cascade after the mixed-set diagnostic. */
size_t freya_checker_overload_candidates(FreyaChecker *checker,
                                         const char *name,
                                         FreyaVec *out) {
    size_t i;
    freya_vec_init(out, sizeof(FreyaOverloadCandidate));
    for (i = 0; i < checker->overload_functions.count; i++) {
        FreyaFunction *function = *(FreyaFunction **)freya_vec_get(
            &checker->overload_functions, i);
        const char *set_name =
            function->overload_name != NULL
                ? function->overload_name
                : function->name;
        if (strcmp(set_name, name) == 0) {
            FreyaOverloadCandidate candidate;
            candidate.function = function;
            candidate.implement = NULL;
            FREYA_VEC_PUSH(checker->arena, out,
                           FreyaOverloadCandidate, candidate);
        }
    }
    return out->count;
}

/* Collects the inherent method set for a receiver type, name,
   and static category. Returns the member count; zero when
   the name is not an overload set on that receiver. */
size_t freya_checker_method_overload_candidates(
    FreyaChecker *checker, const FreyaType *receiver,
    const char *name, int is_static, FreyaVec *out) {
    size_t i;
    freya_vec_init(out, sizeof(FreyaOverloadCandidate));
    for (i = 0; i < checker->overload_methods.count; i++) {
        const FreyaOverloadCandidate *member =
            (const FreyaOverloadCandidate *)freya_vec_get(
                &checker->overload_methods, i);
        const char *set_name =
            member->function->overload_name != NULL
                ? member->function->overload_name
                : member->function->name;
        if (strcmp(set_name, name) == 0 &&
            member->function->is_static == is_static &&
            freya_type_equal(member->implement->receiver, receiver)) {
            FREYA_VEC_PUSH(checker->arena, out,
                           FreyaOverloadCandidate, *member);
        }
    }
    return out->count;
}

/* Whether a value of actual type coerces to the dynamic type
   expected, without diagnosing: the applicability half of
   freya_checker_maybe_coerce_dynamic. */
static int dynamic_coercible(FreyaChecker *checker,
                         const FreyaType *actual,
                         const FreyaType *expected) {
    FreyaBound bound;
    const FreyaTraitDecl *trait;
    if (expected->kind != FREYA_TYPE_DYNAMIC ||
        expected->struct_name == NULL) {
        return 0;
    }
    trait = freya_checker_find_trait(checker,
                                     expected->struct_name);
    if (trait == NULL) {
        return 0;
    }
    memset(&bound, 0, sizeof bound);
    bound.trait_name = expected->struct_name;
    bound.type_args = expected->type_args;
    if (actual->kind == FREYA_TYPE_DYNAMIC) {
        const FreyaTraitDecl *source =
            freya_checker_find_trait(checker,
                                     actual->struct_name);
        FreyaVec closure;
        size_t i;
        if (source == NULL) {
            return 0;
        }
        freya_vec_init(&closure, sizeof(FreyaBound));
        freya_checker_trait_supertrait_bounds(
            checker, source, &actual->type_args, &closure);
        for (i = 0; i < closure.count; i++) {
            if (freya_checker_bound_equal(
                    (const FreyaBound *)freya_vec_get(&closure, i),
                    &bound)) {
                return 1;
            }
        }
        return 0;
    }
    if (actual->kind == FREYA_TYPE_STRUCT ||
        actual->kind == FREYA_TYPE_ENUM ||
        actual->kind == FREYA_TYPE_PARAM) {
        if (freya_checker_type_satisfies(checker, actual,
                                         &bound)) {
            return 1;
        }
    }
    if (strcmp(expected->struct_name, "Iterator") == 0 &&
        expected->type_args.count == 1) {
        const FreyaType *want = *(FreyaType *const *)freya_vec_get(
            &expected->type_args, 0);
        const FreyaType *elem = NULL;
        if (actual->kind == FREYA_TYPE_ITERATOR ||
            actual->kind == FREYA_TYPE_ARRAY) {
            elem = actual->elem;
        } else if (actual->kind == FREYA_TYPE_STRING) {
            return want->kind == FREYA_TYPE_CHARACTER;
        } else if (actual->kind == FREYA_TYPE_RANGE) {
            return want->kind == FREYA_TYPE_INTEGER;
        } else if (actual->kind == FREYA_TYPE_SET &&
                   actual->type_args.count == 1) {
            elem = *(FreyaType *const *)freya_vec_get(
                &actual->type_args, 0);
        }
        if (elem != NULL && freya_type_equal(elem, want)) {
            return 1;
        }
    }
    return 0;
}

/* An argument whose type is fixed only by the expected type:
   an overload set used as a value, an empty array or
   collection literal, or None. It is checked after the
   member is chosen, against that member's parameter type;
   applicability is decided from its shape. */
static int arg_is_deferred(FreyaChecker *checker,
                           const FreyaExpr *arg) {
    if (arg->kind == FREYA_EXPR_ARRAY_LITERAL &&
        arg->args.count == 0) {
        return 1;
    }
    if (arg->kind == FREYA_EXPR_COLLECTION_LITERAL &&
        arg->args.count == 0) {
        return 1;
    }
    if (arg->kind == FREYA_EXPR_ENUM_VARIANT &&
        arg->text != NULL && strcmp(arg->text, "None") == 0 &&
        arg->type_args.count == 0 && arg->args.count == 0) {
        return 1;
    }
    if (arg->kind == FREYA_EXPR_NAME && arg->text != NULL) {
        FreyaVec candidates;
        if (freya_checker_find_symbol(checker, arg->text) ==
                NULL &&
            freya_checker_overload_candidates(checker, arg->text,
                                              &candidates) > 0) {
            return 1;
        }
    }
    if (arg->kind == FREYA_EXPR_FUNCTION_REF && arg->text != NULL) {
        FreyaVec candidates;
        if (freya_checker_overload_candidates(checker, arg->text,
                                              &candidates) > 0) {
            return 1;
        }
    }
    return 0;
}

/* Applicability score of one argument for one parameter:
   0 exact, 1 dynamic coercion, -1 inapplicable. Deferred
   arguments score from their shape. */
static int arg_score(FreyaChecker *checker, const FreyaExpr *arg,
                     const FreyaType *actual, int deferred,
                     const FreyaType *param_type) {
    if (param_type == NULL) {
        return -1;
    }
    if (deferred) {
        if (arg->kind == FREYA_EXPR_ARRAY_LITERAL) {
            if (param_type->kind == FREYA_TYPE_ARRAY) {
                return 0;
            }
            /* An empty array also coerces to dynamic
               Iterator<T> for any T. */
            return param_type->kind == FREYA_TYPE_DYNAMIC &&
                           param_type->struct_name != NULL &&
                           strcmp(param_type->struct_name,
                                  "Iterator") == 0
                       ? 1
                       : -1;
        }
        if (arg->kind == FREYA_EXPR_COLLECTION_LITERAL) {
            return param_type->kind == FREYA_TYPE_MAP ||
                           param_type->kind == FREYA_TYPE_SET
                       ? 0
                       : -1;
        }
        if (arg->text != NULL && strcmp(arg->text, "None") == 0) {
            return param_type->kind == FREYA_TYPE_ENUM &&
                           param_type->struct_name != NULL &&
                           strcmp(param_type->struct_name,
                                  "Option") == 0
                       ? 0
                       : -1;
        }
        /* An overload set as a value applies to a Function
           parameter one member matches exactly. */
        if (param_type->kind != FREYA_TYPE_FUNCTION) {
            return -1;
        }
        {
            FreyaVec candidates;
            size_t i;
            freya_checker_overload_candidates(checker, arg->text,
                                              &candidates);
            for (i = 0; i < candidates.count; i++) {
                const FreyaOverloadCandidate *candidate =
                    (const FreyaOverloadCandidate *)
                        freya_vec_get(&candidates, i);
                FreyaType *member_type =
                    freya_checker_function_type(
                        checker, candidate->function, NULL);
                if (freya_type_equal(member_type, param_type)) {
                    return 0;
                }
            }
            return -1;
        }
    }
    if (actual->kind == FREYA_TYPE_ERROR ||
        param_type->kind == FREYA_TYPE_ERROR) {
        return 0;
    }
    if (freya_type_equal(actual, param_type)) {
        return 0;
    }
    if (dynamic_coercible(checker, actual, param_type)) {
        return 1;
    }
    return -1;
}

typedef struct {
    const FreyaOverloadCandidate *candidate;
    FreyaExpr **slots; /* per parameter, NULL for a default */
    int *scores;       /* per argument position in slots */
    size_t param_count;
    int applicable;
} Scored;

/* Maps the call arguments onto one candidate's parameters.
   Returns 0 when the argument count or names cannot apply. */
static int map_args(FreyaChecker *checker, FreyaExpr *expr,
                    Scored *scored) {
    const FreyaFunction *function = scored->candidate->function;
    size_t offset = param_offset(function, scored->candidate->implement);
    size_t total = function->params.count - offset;
    const FreyaParam *last =
        total == 0 ? NULL : param_at(function, offset + total - 1);
    int variadic = last != NULL && last->is_variadic;
    size_t fixed = variadic ? total - 1 : total;
    size_t positional = 0;
    size_t i;
    scored->param_count = fixed;
    scored->slots = (FreyaExpr **)freya_arena_alloc(
        checker->arena,
        (fixed == 0 ? 1 : fixed) * sizeof *scored->slots);
    scored->scores = (int *)freya_arena_alloc(
        checker->arena,
        (fixed == 0 ? 1 : fixed) * sizeof *scored->scores);
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        const char *name = i < expr->arg_names.count
                               ? *(const char **)freya_vec_get(
                                     &expr->arg_names, i)
                               : NULL;
        if (name != NULL) {
            size_t j;
            int placed = 0;
            for (j = 0; j < fixed; j++) {
                if (strcmp(param_at(function, offset + j)->name,
                           name) == 0) {
                    if (scored->slots[j] != NULL) {
                        return 0;
                    }
                    scored->slots[j] = arg;
                    placed = 1;
                    break;
                }
            }
            if (!placed) {
                return 0;
            }
        } else if (positional < fixed) {
            if (scored->slots[positional] != NULL) {
                return 0;
            }
            scored->slots[positional] = arg;
            positional++;
        } else if (!variadic) {
            return 0;
        }
        /* Variadic trailing arguments belong to a plain member
           of a mixed set; they are scored with the fixed
           parameters below through the variadic element type
           and packed by the caller. */
    }
    for (i = 0; i < fixed; i++) {
        if (scored->slots[i] == NULL &&
            param_at(function, offset + i)->default_value ==
                NULL) {
            return 0;
        }
    }
    return 1;
}

static const char *candidate_list(FreyaChecker *checker,
                                  const FreyaVec *candidates,
                                  const Scored *scored,
                                  int only_applicable) {
    FreyaVec text;
    size_t i;
    int first = 1;
    freya_vec_init(&text, sizeof(char));
    for (i = 0; i < candidates->count; i++) {
        const FreyaOverloadCandidate *candidate =
            (const FreyaOverloadCandidate *)freya_vec_get(
                candidates, i);
        const char *signature;
        if (only_applicable && !scored[i].applicable) {
            continue;
        }
        if (!first) {
            freya_vec_append(checker->arena, &text, ", ", 2);
        }
        first = 0;
        signature = signature_text(checker, candidate->function,
                                   candidate->implement);
        freya_vec_append(checker->arena, &text, signature,
                         strlen(signature));
    }
    FREYA_VEC_PUSH(checker->arena, &text, char, '\0');
    return (const char *)text.items;
}

/* Resolves one overload call. Arguments are checked once;
   the chosen candidate's parameters then supply the expected
   types for deferred arguments and dynamic coercions, and the
   argument list is rewritten into parameter order. Returns
   the chosen candidate, or NULL after an ambiguous or
   no-match diagnostic listing the candidates. */
const FreyaOverloadCandidate *freya_checker_resolve_overload(
    FreyaChecker *checker, FreyaExpr *expr,
    const FreyaVec *candidates, const char *display_name) {
    size_t i;
    size_t j;
    FreyaType **actuals = (FreyaType **)freya_arena_alloc(
        checker->arena,
        (expr->args.count == 0 ? 1 : expr->args.count) *
            sizeof *actuals);
    int *deferred = (int *)freya_arena_alloc(
        checker->arena,
        (expr->args.count == 0 ? 1 : expr->args.count) *
            sizeof *deferred);
    Scored *scored = (Scored *)freya_arena_alloc(
        checker->arena, candidates->count * sizeof *scored);
    const FreyaOverloadCandidate *chosen = NULL;
    size_t chosen_at = 0;
    size_t best_count = 0;
    for (i = 0; i < expr->args.count; i++) {
        FreyaExpr *arg =
            *(FreyaExpr **)freya_vec_get(&expr->args, i);
        deferred[i] = arg_is_deferred(checker, arg);
        actuals[i] = deferred[i]
                         ? NULL
                         : freya_checker_check_expr(checker, arg,
                                                    NULL);
    }
    for (i = 0; i < candidates->count; i++) {
        const FreyaFunction *function;
        size_t offset;
        scored[i].candidate =
            (const FreyaOverloadCandidate *)freya_vec_get(
                candidates, i);
        scored[i].applicable = map_args(checker, expr, &scored[i]);
        if (!scored[i].applicable) {
            continue;
        }
        function = scored[i].candidate->function;
        offset = param_offset(function, scored[i].candidate->implement);
        for (j = 0; j < scored[i].param_count; j++) {
            FreyaExpr *arg = scored[i].slots[j];
            size_t at;
            if (arg == NULL) {
                scored[i].scores[j] = 0; /* a default */
                continue;
            }
            for (at = 0; at < expr->args.count; at++) {
                if (*(FreyaExpr **)freya_vec_get(&expr->args,
                                                 at) == arg) {
                    break;
                }
            }
            scored[i].scores[j] = arg_score(
                checker, arg, actuals[at], deferred[at],
                param_at(function, offset + j)->type);
            if (scored[i].scores[j] < 0) {
                scored[i].applicable = 0;
                break;
            }
        }
        /* Variadic trailing arguments of a plain member. */
        if (scored[i].applicable &&
            function->params.count > offset &&
            param_at(function, function->params.count - 1)
                ->is_variadic) {
            const FreyaType *elem =
                param_at(function, function->params.count - 1)
                    ->type;
            size_t fixed = scored[i].param_count;
            size_t positional = 0;
            size_t k;
            for (k = 0; k < expr->args.count; k++) {
                const char *name =
                    k < expr->arg_names.count
                        ? *(const char **)freya_vec_get(
                              &expr->arg_names, k)
                        : NULL;
                if (name != NULL) {
                    continue;
                }
                positional++;
                if (positional > fixed) {
                    FreyaExpr *arg = *(FreyaExpr **)freya_vec_get(
                        &expr->args, k);
                    if (arg_score(checker, arg, actuals[k],
                                  deferred[k], elem) < 0) {
                        scored[i].applicable = 0;
                    }
                }
            }
        }
    }
    /* The best candidates are the applicable ones no other
       applicable candidate dominates argument by argument. */
    for (i = 0; i < candidates->count; i++) {
        int dominated = 0;
        if (!scored[i].applicable) {
            continue;
        }
        for (j = 0; j < candidates->count && !dominated; j++) {
            size_t k;
            int all_le = 1;
            int any_lt = 0;
            if (j == i || !scored[j].applicable ||
                scored[j].param_count != scored[i].param_count) {
                continue;
            }
            for (k = 0; k < scored[i].param_count; k++) {
                if (scored[j].scores[k] > scored[i].scores[k]) {
                    all_le = 0;
                }
                if (scored[j].scores[k] < scored[i].scores[k]) {
                    any_lt = 1;
                }
            }
            if (all_le && any_lt) {
                dominated = 1;
            }
        }
        if (!dominated) {
            best_count++;
            chosen = scored[i].candidate;
            chosen_at = i;
        }
    }
    if (best_count != 1) {
        /* Deferred arguments still need checking so their own
           diagnostics are not lost. */
        for (i = 0; i < expr->args.count; i++) {
            if (deferred[i]) {
                freya_checker_check_expr(
                    checker,
                    *(FreyaExpr **)freya_vec_get(&expr->args, i),
                    NULL);
            }
        }
        if (best_count == 0) {
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_OVERLOAD_NO_MATCH,
                "no overload of '%s' matches the argument "
                "types; candidates are %s",
                display_name,
                candidate_list(checker, candidates, scored, 0));
        } else {
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_OVERLOAD_AMBIGUOUS,
                "call to '%s' is ambiguous; more than one "
                "overload applies: %s",
                display_name,
                candidate_list(checker, candidates, scored, 1));
        }
        return NULL;
    }
    {
        const FreyaFunction *function = chosen->function;
        size_t offset = param_offset(function, chosen->implement);
        FreyaVec ordered;
        FreyaVec trailing;
        size_t positional = 0;
        freya_vec_init(&ordered, sizeof(FreyaExpr *));
        freya_vec_init(&trailing, sizeof(FreyaExpr *));
        for (j = 0; j < scored[chosen_at].param_count; j++) {
            FreyaExpr *arg = scored[chosen_at].slots[j];
            const FreyaParam *param =
                param_at(function, offset + j);
            size_t at;
            if (arg == NULL) {
                /* A plain member's default, cloned as in
                   ordinary argument normalization. */
                FreyaExpr *clone = (FreyaExpr *)freya_arena_alloc(
                    checker->arena, sizeof *clone);
                *clone = *param->default_value;
                clone->type = NULL;
                freya_checker_check_expr(checker, clone,
                                         param->type);
                FREYA_VEC_PUSH(checker->arena, &ordered,
                               FreyaExpr *, clone);
                continue;
            }
            for (at = 0; at < expr->args.count; at++) {
                if (*(FreyaExpr **)freya_vec_get(&expr->args,
                                                 at) == arg) {
                    break;
                }
            }
            if (deferred[at]) {
                FreyaType *actual = freya_checker_check_expr(
                    checker, arg, param->type);
                freya_checker_expect_type(
                    checker, arg->span, param->type, actual,
                    "argument type mismatch");
            } else if (scored[chosen_at].scores[j] == 1 &&
                       !param->is_reference) {
                freya_checker_maybe_coerce_dynamic(
                    checker, arg, param->type, actuals[at]);
            }
            if (param->is_reference) {
                freya_checker_reference_kind_allowed(
                    checker, param->type, arg->span,
                    "a reference parameter");
                freya_checker_mark_reference_place(
                    checker, arg, param->type, 0,
                    "an argument to a reference parameter");
            }
            FREYA_VEC_PUSH(checker->arena, &ordered, FreyaExpr *,
                           arg);
        }
        if (function->params.count > offset &&
            param_at(function, function->params.count - 1)
                ->is_variadic) {
            const FreyaParam *last =
                param_at(function, function->params.count - 1);
            for (i = 0; i < expr->args.count; i++) {
                const char *name =
                    i < expr->arg_names.count
                        ? *(const char **)freya_vec_get(
                              &expr->arg_names, i)
                        : NULL;
                FreyaExpr *arg;
                if (name != NULL) {
                    continue;
                }
                positional++;
                if (positional <= scored[chosen_at].param_count) {
                    continue;
                }
                arg = *(FreyaExpr **)freya_vec_get(&expr->args, i);
                if (deferred[i]) {
                    freya_checker_check_expr(checker, arg,
                                             last->type);
                } else {
                    freya_checker_maybe_coerce_dynamic(
                        checker, arg, last->type, actuals[i]);
                }
                FREYA_VEC_PUSH(checker->arena, &trailing,
                               FreyaExpr *, arg);
            }
        }
        expr->args = ordered;
        for (i = 0; i < trailing.count; i++) {
            FREYA_VEC_PUSH(checker->arena, &expr->args, FreyaExpr *,
                           *(FreyaExpr **)freya_vec_get(&trailing,
                                                        i));
        }
        expr->arg_names.count = 0;
        expr->pack_variadic = trailing.count > 0 ||
                              (function->params.count > offset &&
                               param_at(function,
                                        function->params.count - 1)
                                   ->is_variadic);
        expr->variadic_count = trailing.count;
    }
    return chosen;
}

/* Function-as-value selection: the expected Function type
   picks the one member whose type it equals. Without an
   expected Function type the set is ambiguous. Returns the
   member, or NULL after a diagnostic listing the set. */
const FreyaFunction *freya_checker_select_overload_value(
    FreyaChecker *checker, FreyaExpr *expr,
    const FreyaVec *candidates, const char *display_name,
    FreyaType *expected) {
    size_t i;
    if (expected != NULL &&
        expected->kind == FREYA_TYPE_FUNCTION) {
        for (i = 0; i < candidates->count; i++) {
            const FreyaOverloadCandidate *candidate =
                (const FreyaOverloadCandidate *)freya_vec_get(
                    candidates, i);
            FreyaType *member_type = freya_checker_function_type(
                checker, candidate->function, NULL);
            if (freya_type_equal(member_type, expected)) {
                return candidate->function;
            }
        }
        {
            char expected_name[192];
            freya_checker_diag(
                checker, expr->span,
                FREYA_DIAG_OVERLOAD_NO_MATCH,
                "no overload of '%s' has type %s; candidates "
                "are %s",
                display_name,
                freya_type_name(expected, expected_name,
                                sizeof expected_name),
                candidate_list(checker, candidates, NULL, 0));
        }
        return NULL;
    }
    freya_checker_diag(
        checker, expr->span, FREYA_DIAG_OVERLOAD_AMBIGUOUS,
        "'%s' is an overload set and cannot be used as a "
        "value without an expected Function type; candidates "
        "are %s",
        display_name,
        candidate_list(checker, candidates, NULL, 0));
    return NULL;
}
