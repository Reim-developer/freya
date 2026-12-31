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
 * Resolution is exact: an argument applies only to a parameter
 * of the same type. A concrete value does not make a SHARED
 * DYNAMIC Trait member viable; the caller writes the explicit
 * AS conversion and the resulting trait object matches exactly.
 * Candidates that neither dominate nor are dominated are an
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


/* The type parameters a candidate is instantiated with:
   implement parameters first, then the member's own. */
static void combined_params(FreyaChecker *checker,
                            const FreyaFunction *function,
                            const FreyaImplementDecl *implement,
                            FreyaVec *out) {
    size_t i;
    freya_vec_init(out, sizeof(FreyaTypeParam));
    if (implement != NULL) {
        for (i = 0; i < implement->type_params.count; i++) {
            FREYA_VEC_PUSH(checker->arena, out, FreyaTypeParam,
                           *(const FreyaTypeParam *)freya_vec_get(
                               &implement->type_params, i));
        }
    }
    for (i = 0; i < function->type_params.count; i++) {
        FREYA_VEC_PUSH(checker->arena, out, FreyaTypeParam,
                       *(const FreyaTypeParam *)freya_vec_get(
                           &function->type_params, i));
    }
}

static int param_index(const FreyaVec *params, const char *name) {
    size_t i;
    if (name == NULL) {
        return -1;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (param->name != NULL && strcmp(param->name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Type equality up to renaming the combined type parameters
   by position: T against U at the same position is equal,
   T against a concrete type or another position is not.
   Bounds, return types, and asynchronous form never enter
   the comparison, so members differing only in those are
   alpha-equivalent duplicates. */
static int type_alpha_equal(const FreyaType *a, const FreyaVec *a_params,
                            const FreyaType *b,
                            const FreyaVec *b_params) {
    size_t i;
    int a_index;
    int b_index;
    if (a == NULL || b == NULL) {
        return a == b;
    }
    a_index = a->kind == FREYA_TYPE_PARAM
                  ? param_index(a_params, a->struct_name)
                  : -1;
    b_index = b->kind == FREYA_TYPE_PARAM
                  ? param_index(b_params, b->struct_name)
                  : -1;
    if (a_index >= 0 || b_index >= 0) {
        return a_index >= 0 && a_index == b_index;
    }
    if (a->kind != b->kind || a->is_shared != b->is_shared) {
        return 0;
    }
    if ((a->struct_name == NULL) != (b->struct_name == NULL) ||
        (a->struct_name != NULL &&
         strcmp(a->struct_name, b->struct_name) != 0)) {
        return 0;
    }
    if ((a->elem == NULL) != (b->elem == NULL) ||
        (a->elem != NULL &&
         !type_alpha_equal(a->elem, a_params, b->elem, b_params))) {
        return 0;
    }
    if (a->type_args.count != b->type_args.count ||
        a->params.count != b->params.count) {
        return 0;
    }
    for (i = 0; i < a->type_args.count; i++) {
        if (!type_alpha_equal(
                *(FreyaType *const *)freya_vec_get(&a->type_args, i),
                a_params,
                *(FreyaType *const *)freya_vec_get(&b->type_args, i),
                b_params)) {
            return 0;
        }
    }
    for (i = 0; i < a->params.count; i++) {
        if (!type_alpha_equal(
                *(FreyaType *const *)freya_vec_get(&a->params, i),
                a_params,
                *(FreyaType *const *)freya_vec_get(&b->params, i),
                b_params)) {
            return 0;
        }
    }
    if ((a->return_type == NULL) != (b->return_type == NULL) ||
        (a->return_type != NULL &&
         !type_alpha_equal(a->return_type, a_params, b->return_type,
                           b_params))) {
        return 0;
    }
    return 1;
}

/* Two receiver patterns name the same set when they agree up
   to renaming the implement parameters: Box OF T and
   Box OF U group together, Box OF integer does not. */
static int receiver_alpha_equal(const FreyaImplementDecl *a,
                                const FreyaImplementDecl *b) {
    if (a->type_params.count != b->type_params.count) {
        return 0;
    }
    return type_alpha_equal(a->receiver, &a->type_params, b->receiver,
                            &b->type_params);
}

FreyaType *freya_checker_overload_substituted(
    FreyaChecker *checker, const FreyaOverloadCandidate *candidate,
    const FreyaType *type) {
    FreyaVec params;
    if (type == NULL || candidate->type_args.count == 0) {
        return (FreyaType *)type;
    }
    combined_params(checker, candidate->function,
                    candidate->implement, &params);
    if (params.count != candidate->type_args.count) {
        return (FreyaType *)type;
    }
    return freya_checker_substitute_type(checker, type, &params,
                                         &candidate->type_args);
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
    {
        FreyaVec params;
        combined_params(checker, function, implement, &params);
        if (params.count > 0) {
            freya_vec_append(checker->arena, &text, " OF ", 4);
            for (i = 0; i < params.count; i++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(&params, i);
                if (i > 0) {
                    freya_vec_append(checker->arena, &text,
                                     " AND ", 5);
                }
                freya_vec_append(checker->arena, &text, param->name,
                                 strlen(param->name));
            }
            freya_vec_append(checker->arena, &text, " WHERE ", 7);
            for (i = 0; i < params.count; i++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(&params, i);
                char bound_buffer[256];
                if (i > 0) {
                    freya_vec_append(checker->arena, &text, ", ", 2);
                }
                freya_vec_append(checker->arena, &text, param->name,
                                 strlen(param->name));
                freya_vec_append(checker->arena, &text, ": ", 2);
                bound_buffer[0] = '\0';
                if (param->bound_expr != NULL) {
                    freya_checker_bound_expr_name(
                        param->bound_expr, bound_buffer,
                        sizeof bound_buffer);
                }
                freya_vec_append(checker->arena, &text, bound_buffer,
                                 strlen(bound_buffer));
            }
        }
    }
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
    {
        const char *returns_text = function->return_is_reference
                                       ? ") returns reference "
                                       : ") returns ";
        freya_vec_append(checker->arena, &text, returns_text,
                         strlen(returns_text));
    }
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

static int signatures_equal(FreyaChecker *checker,
                            const FreyaFunction *a,
                            const FreyaImplementDecl *a_implement,
                            const FreyaFunction *b,
                            const FreyaImplementDecl *b_implement) {
    size_t a_offset = param_offset(a, a_implement);
    size_t b_offset = param_offset(b, b_implement);
    FreyaVec a_params;
    FreyaVec b_params;
    size_t i;
    combined_params(checker, a, a_implement, &a_params);
    combined_params(checker, b, b_implement, &b_params);
    if (a_params.count != b_params.count ||
        a->params.count - a_offset != b->params.count - b_offset) {
        return 0;
    }
    for (i = 0; i < a->params.count - a_offset; i++) {
        const FreyaType *a_type = param_at(a, a_offset + i)->type;
        const FreyaType *b_type = param_at(b, b_offset + i)->type;
        if (a_type == NULL || b_type == NULL ||
            !type_alpha_equal(a_type, &a_params, b_type, &b_params)) {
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
            freya_vec_init(&candidate.type_args,
                           sizeof(FreyaType *));
            freya_vec_init(&candidate.implement_args,
                           sizeof(FreyaType *));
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
                "the 'OVERLOAD' marker",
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
            if (signatures_equal(checker, function, member->implement,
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
                           "trait method '%s' cannot be overloaded; a trait declares one method of each name",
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
    {
        FreyaVec params;
        combined_params(checker, function, implement, &params);
        if (params.count > 0) {
            /* A generic member and a non-generic member can
               share the written parameter types; the arity
               keeps their lowered names apart. */
            char arity[32];
            snprintf(arity, sizeof arity, "$of%zu", params.count);
            freya_vec_append(checker->arena, &text, arity,
                             strlen(arity));
        }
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

/* One overload set being grouped: its source name and its
   members in declaration order. Groups themselves are kept
   in first-occurrence order, where the first occurrence is
   any member of the set, plain or marked, so diagnostics
   keep the order a scan of every declaration produced. */
typedef struct {
    const char *name;
    FreyaVec members; /* SetMember */
} SetGroup;

static size_t group_create(FreyaChecker *checker, FreyaVec *groups,
                           const char *name) {
    SetGroup *group =
        (SetGroup *)freya_vec_push(checker->arena, groups);
    group->name = name;
    freya_vec_init(&group->members, sizeof(SetMember));
    return groups->count - 1;
}

static void group_add(FreyaChecker *checker, FreyaVec *groups,
                      size_t group_index, FreyaFunction *function,
                      const FreyaImplementDecl *implement) {
    SetGroup *group =
        (SetGroup *)freya_vec_get(groups, group_index);
    SetMember member;
    member.function = function;
    member.implement = implement;
    FREYA_VEC_PUSH(checker->arena, &group->members, SetMember,
                   member);
}

static void validate_groups(FreyaChecker *checker,
                            const FreyaVec *groups) {
    size_t i;
    for (i = 0; i < groups->count; i++) {
        const SetGroup *group =
            (const SetGroup *)freya_vec_get(groups, i);
        validate_set(checker, group->name, &group->members);
    }
}

/* Free-function sets, grouped by qualified name. Only a name
   some member marks OVERLOAD can be a set, so the index
   holds exactly those names: a program with no overloads
   pays one scan, and a program with few pays one hash
   lookup per function instead of a scan of every earlier
   and later function per function. The index value is the
   group index plus one, or zero while the group has not
   been created; creating it at the first member of the
   name, plain or marked, preserves group order. */
static void validate_free_sets(FreyaChecker *checker) {
    FreyaNameIndex index;
    FreyaVec groups;
    size_t i;
    freya_name_index_init(&index, 64);
    for (i = 0; i < checker->program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &checker->program->functions, i);
        if (function->is_overload) {
            freya_name_index_put_first(&index, function->name, 0,
                                       NULL);
        }
    }
    if (index.count == 0) {
        freya_name_index_free(&index);
        return;
    }
    freya_vec_init(&groups, sizeof(SetGroup));
    for (i = 0; i < checker->program->functions.count; i++) {
        FreyaFunction *function = (FreyaFunction *)freya_vec_get(
            &checker->program->functions, i);
        size_t value;
        size_t group_index;
        if (!freya_name_index_get(&index, function->name,
                                  &value)) {
            continue;
        }
        if (value == 0) {
            group_index =
                group_create(checker, &groups, function->name);
            freya_name_index_put(&index, function->name,
                                 group_index + 1, NULL, NULL);
        } else {
            group_index = value - 1;
        }
        group_add(checker, &groups, group_index, function, NULL);
    }
    validate_groups(checker, &groups);
    freya_name_index_free(&index);
}

static void key_append(FreyaChecker *checker, FreyaVec *text,
                       const char *part) {
    freya_vec_append(checker->arena, text, part, strlen(part));
}

static void key_append_size(FreyaChecker *checker, FreyaVec *text,
                            size_t value) {
    char buffer[32];
    snprintf(buffer, sizeof buffer, "%zu;", value);
    key_append(checker, text, buffer);
}

static void key_append_name(FreyaChecker *checker, FreyaVec *text,
                            const char *name) {
    char buffer[32];
    if (name == NULL) {
        key_append(checker, text, "-;");
        return;
    }
    snprintf(buffer, sizeof buffer, "%zu:", strlen(name));
    key_append(checker, text, buffer);
    key_append(checker, text, name);
    key_append(checker, text, ";");
}

/* The alpha-canonical encoding of a receiver type: exactly
   the fields type_alpha_equal compares, with a type
   parameter that names an implement parameter encoded by
   position, so Box OF T and Box OF U encode alike and
   Box OF integer does not. Two receivers encode alike
   exactly when receiver_alpha_equal holds. */
static void receiver_type_key(FreyaChecker *checker, FreyaVec *text,
                              const FreyaType *type,
                              const FreyaVec *type_params) {
    size_t i;
    int index;
    if (type == NULL) {
        key_append(checker, text, "null;");
        return;
    }
    index = type->kind == FREYA_TYPE_PARAM
                ? param_index(type_params, type->struct_name)
                : -1;
    if (index >= 0) {
        key_append(checker, text, "param");
        key_append_size(checker, text, (size_t)index);
        return;
    }
    key_append_size(checker, text, (size_t)type->kind);
    key_append(checker, text,
               type->is_shared ? "shared;" : "bare;");
    key_append_name(checker, text, type->struct_name);
    if (type->elem == NULL) {
        key_append(checker, text, "elem0;");
    } else {
        key_append(checker, text, "elem1;");
        receiver_type_key(checker, text, type->elem, type_params);
    }
    key_append_size(checker, text, type->type_args.count);
    for (i = 0; i < type->type_args.count; i++) {
        receiver_type_key(
            checker, text,
            *(FreyaType *const *)freya_vec_get(&type->type_args, i),
            type_params);
    }
    key_append_size(checker, text, type->params.count);
    for (i = 0; i < type->params.count; i++) {
        receiver_type_key(
            checker, text,
            *(FreyaType *const *)freya_vec_get(&type->params, i),
            type_params);
    }
    if (type->return_type == NULL) {
        key_append(checker, text, "return0;");
    } else {
        key_append(checker, text, "return1;");
        receiver_type_key(checker, text, type->return_type,
                          type_params);
    }
}

static const char *receiver_key(FreyaChecker *checker,
                                const FreyaImplementDecl *implement) {
    FreyaVec text;
    freya_vec_init(&text, sizeof(char));
    key_append_size(checker, &text, implement->type_params.count);
    receiver_type_key(checker, &text, implement->receiver,
                      &implement->type_params);
    FREYA_VEC_PUSH(checker->arena, &text, char, '\0');
    return (const char *)text.items;
}

static const char *method_group_key(FreyaChecker *checker,
                                    const char *receiver,
                                    const FreyaFunction *method) {
    FreyaVec text;
    freya_vec_init(&text, sizeof(char));
    key_append(checker, &text, receiver);
    key_append_name(checker, &text, method->name);
    key_append(checker, &text,
               method->is_static ? "static;" : "instance;");
    FREYA_VEC_PUSH(checker->arena, &text, char, '\0');
    return (const char *)text.items;
}

/* The overload methods sharing one overlap bucket: one
   receiver kind, name, type argument count, method name,
   and static category. Only whether a second alpha pattern
   exists matters beside one representative pattern, for
   the plain-method overlap diagnostic below. */
typedef struct {
    size_t generic_distinct; /* capped at two */
    const FreyaImplementDecl *generic_rep;
    size_t all_distinct; /* capped at two */
    const FreyaImplementDecl *all_rep;
} OverlapBucket;

static const char *overlap_key(FreyaChecker *checker,
                               const FreyaImplementDecl *implement,
                               const FreyaFunction *method) {
    FreyaVec text;
    freya_vec_init(&text, sizeof(char));
    key_append_size(checker, &text,
                    (size_t)implement->receiver->kind);
    key_append(checker, &text,
               implement->receiver->is_shared ? "shared;"
                                               : "bare;");
    key_append_name(checker, &text,
                    implement->receiver->struct_name);
    key_append_size(checker, &text,
                    implement->receiver->type_args.count);
    key_append_name(checker, &text, method->name);
    key_append(checker, &text,
               method->is_static ? "static;" : "instance;");
    FREYA_VEC_PUSH(checker->arena, &text, char, '\0');
    return (const char *)text.items;
}

static void overlap_record(OverlapBucket *bucket,
                           const FreyaImplementDecl *implement) {
    if (bucket->all_distinct == 0) {
        bucket->all_distinct = 1;
        bucket->all_rep = implement;
    } else if (bucket->all_distinct == 1 &&
               !receiver_alpha_equal(bucket->all_rep, implement)) {
        bucket->all_distinct = 2;
    }
    if (implement->type_params.count == 0) {
        return;
    }
    if (bucket->generic_distinct == 0) {
        bucket->generic_distinct = 1;
        bucket->generic_rep = implement;
    } else if (bucket->generic_distinct == 1 &&
               !receiver_alpha_equal(bucket->generic_rep,
                                     implement)) {
        bucket->generic_distinct = 2;
    }
}

/* Inherent method sets, grouped by receiver pattern, name,
   and static category across every inherent implement,
   then the plain-method overlap diagnostic. Only a method
   name some inherent member marks OVERLOAD can form or
   overlap a set, so both passes index those names and skip
   every other method after one hash lookup; the group key
   carries the alpha-canonical receiver, so many receivers
   sharing one overload name group in expected linear time
   too. Group and member order are declaration order, and
   the overlap diagnostic keeps plain-method order. */
static void validate_method_sets(FreyaChecker *checker) {
    FreyaNameIndex overload_names;
    FreyaNameIndex group_index;
    FreyaVec groups;
    const char **receiver_keys;
    size_t i;
    size_t j;
    freya_name_index_init(&overload_names, 64);
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        const FreyaImplementDecl *implement =
            (const FreyaImplementDecl *)freya_vec_get(
                &checker->program->implement_blocks, i);
        if (implement->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            const FreyaFunction *method =
                (const FreyaFunction *)freya_vec_get(
                    &implement->methods, j);
            if (method->is_overload) {
                freya_name_index_put_first(&overload_names,
                                           method->name, 1, NULL);
            }
        }
    }
    if (overload_names.count == 0) {
        freya_name_index_free(&overload_names);
        return;
    }
    receiver_keys = (const char **)freya_arena_alloc(
        checker->arena,
        sizeof(const char *) *
            (checker->program->implement_blocks.count == 0
                 ? 1
                 : checker->program->implement_blocks.count));
    memset(receiver_keys, 0,
           sizeof(const char *) *
               (checker->program->implement_blocks.count == 0
                    ? 1
                    : checker->program->implement_blocks.count));
    freya_vec_init(&groups, sizeof(SetGroup));
    freya_name_index_init(&group_index, 64);
    for (i = 0; i < checker->program->implement_blocks.count; i++) {
        FreyaImplementDecl *implement =
            (FreyaImplementDecl *)freya_vec_get(
                &checker->program->implement_blocks, i);
        if (implement->trait_name != NULL) {
            continue;
        }
        for (j = 0; j < implement->methods.count; j++) {
            FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                &implement->methods, j);
            const char *key;
            size_t value;
            size_t at;
            if (!freya_name_index_get(&overload_names,
                                      method->name, NULL)) {
                continue;
            }
            if (receiver_keys[i] == NULL) {
                receiver_keys[i] =
                    receiver_key(checker, implement);
            }
            key = method_group_key(checker, receiver_keys[i],
                                   method);
            if (freya_name_index_get(&group_index, key, &value)) {
                at = value - 1;
            } else {
                at = group_create(checker, &groups, method->name);
                freya_name_index_put(&group_index, key, at + 1,
                                     NULL, NULL);
            }
            group_add(checker, &groups, at, method, implement);
        }
    }
    validate_groups(checker, &groups);
    freya_name_index_free(&group_index);
    /* A plain method whose receiver pattern overlaps an
       overload set on another pattern of the same receiver
       (a generic pattern against a concrete instantiation,
       in either direction): calls on the overlap would
       silently lose one side, so the mixed set is diagnosed
       at the plain member. The same alpha pattern is one
       group and validate_set already reports it. Bucketing
       the overload methods first makes each plain method
       one lookup: a second alpha pattern in its bucket, or
       a representative pattern that is not its own, is the
       overlapping set, with the generic side required on
       the overload member when the plain side is concrete.
       A container pattern is richer than an instantiation
       of one declaration, so container members check exact
       receiver-pattern overlap instead of the bucket. */
    {
        FreyaNameIndex bucket_index;
        FreyaVec buckets;
        FreyaVec container_overloads;
        freya_vec_init(&buckets, sizeof(OverlapBucket));
        freya_vec_init(&container_overloads,
                       sizeof(FreyaOverloadCandidate));
        freya_name_index_init(&bucket_index, 64);
        for (i = 0; i < checker->program->implement_blocks.count;
             i++) {
            const FreyaImplementDecl *implement =
                (const FreyaImplementDecl *)freya_vec_get(
                    &checker->program->implement_blocks, i);
            if (implement->trait_name != NULL ||
                implement->receiver == NULL) {
                continue;
            }
            for (j = 0; j < implement->methods.count; j++) {
                const FreyaFunction *method =
                    (const FreyaFunction *)freya_vec_get(
                        &implement->methods, j);
                const char *key;
                size_t value;
                OverlapBucket *bucket;
                if (!method->is_overload) {
                    continue;
                }
                if (implement->receiver->kind ==
                        FREYA_TYPE_ARRAY ||
                    implement->receiver->kind == FREYA_TYPE_MAP ||
                    implement->receiver->kind ==
                        FREYA_TYPE_SET) {
                    FreyaOverloadCandidate candidate;
                    candidate.function =
                        (FreyaFunction *)method;
                    candidate.implement = implement;
                    freya_vec_init(&candidate.type_args,
                                   sizeof(FreyaType *));
                    freya_vec_init(&candidate.implement_args,
                                   sizeof(FreyaType *));
                    FREYA_VEC_PUSH(checker->arena,
                                   &container_overloads,
                                   FreyaOverloadCandidate,
                                   candidate);
                    continue;
                }
                key = overlap_key(checker, implement, method);
                if (freya_name_index_get(&bucket_index, key,
                                         &value)) {
                    bucket = (OverlapBucket *)freya_vec_get(
                        &buckets, value - 1);
                } else {
                    bucket = (OverlapBucket *)freya_vec_push(
                        checker->arena, &buckets);
                    memset(bucket, 0, sizeof *bucket);
                    freya_name_index_put(&bucket_index, key,
                                         buckets.count, NULL,
                                         NULL);
                }
                overlap_record(bucket, implement);
            }
        }
        for (i = 0; i < checker->program->implement_blocks.count;
             i++) {
            const FreyaImplementDecl *implement =
                (const FreyaImplementDecl *)freya_vec_get(
                    &checker->program->implement_blocks, i);
            if (implement->trait_name != NULL ||
                implement->receiver == NULL) {
                continue;
            }
            for (j = 0; j < implement->methods.count; j++) {
                const FreyaFunction *method =
                    (const FreyaFunction *)freya_vec_get(
                        &implement->methods, j);
                const char *key;
                size_t value;
                const OverlapBucket *bucket;
                int overlaps;
                if (method->is_overload ||
                    !freya_name_index_get(&overload_names,
                                          method->name, NULL)) {
                    continue;
                }
                if (implement->receiver->kind ==
                        FREYA_TYPE_ARRAY ||
                    implement->receiver->kind == FREYA_TYPE_MAP ||
                    implement->receiver->kind ==
                        FREYA_TYPE_SET) {
                    size_t k;
                    overlaps = 0;
                    for (k = 0;
                         k < container_overloads.count && !overlaps;
                         k++) {
                        const FreyaOverloadCandidate *member =
                            (const FreyaOverloadCandidate *)
                                freya_vec_get(
                                    &container_overloads, k);
                        overlaps =
                            strcmp(member->function->name,
                                   method->name) == 0 &&
                            !receiver_alpha_equal(
                                member->implement, implement) &&
                            freya_checker_receiver_patterns_overlap(
                                checker, member->implement,
                                implement);
                    }
                    if (!overlaps) {
                        continue;
                    }
                    checker->diags->current_file = method->file;
                    freya_checker_diag(
                        checker, method->span,
                        FREYA_DIAG_OVERLOAD_INVALID,
                        "'%s' shares its name with an "
                        "overload set on an instantiation "
                        "of its receiver; every member of "
                        "an overload set must carry the "
                        "'OVERLOAD' marker",
                        method->name);
                    continue;
                }
                key = overlap_key(checker, implement, method);
                if (!freya_name_index_get(&bucket_index, key,
                                          &value)) {
                    continue;
                }
                bucket = (const OverlapBucket *)freya_vec_get(
                    &buckets, value - 1);
                if (implement->type_params.count > 0) {
                    overlaps =
                        bucket->all_distinct >= 2 ||
                        (bucket->all_distinct == 1 &&
                         !receiver_alpha_equal(bucket->all_rep,
                                               implement));
                } else {
                    overlaps =
                        bucket->generic_distinct >= 2 ||
                        (bucket->generic_distinct == 1 &&
                         !receiver_alpha_equal(
                             bucket->generic_rep, implement));
                }
                if (!overlaps) {
                    continue;
                }
                checker->diags->current_file = method->file;
                freya_checker_diag(
                    checker, method->span,
                    FREYA_DIAG_OVERLOAD_INVALID,
                    "'%s' shares its name with an "
                    "overload set on an instantiation "
                    "of its receiver; every member of "
                    "an overload set must carry the "
                    "'OVERLOAD' marker",
                    method->name);
            }
        }
        freya_name_index_free(&bucket_index);
    }
    freya_name_index_free(&overload_names);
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
    validate_free_sets(checker);
    validate_method_sets(checker);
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
            freya_vec_init(&candidate.type_args,
                           sizeof(FreyaType *));
            freya_vec_init(&candidate.implement_args,
                           sizeof(FreyaType *));
            FREYA_VEC_PUSH(checker->arena, out,
                           FreyaOverloadCandidate, candidate);
        }
    }
    return out->count;
}

/* Whether an inherent implement applies to a call receiver,
   and the implement arguments the receiver binds: a
   structure or enumeration pattern applies its parameters
   in order, a container pattern binds them by exact-form
   unification, and a concrete receiver must equal the
   pattern. */
static int receiver_matches(FreyaChecker *checker,
                            const FreyaImplementDecl *implement,
                            const FreyaType *receiver,
                            FreyaVec *args_out) {
    size_t i;
    freya_vec_init(args_out, sizeof(FreyaType *));
    if (implement->receiver->kind == FREYA_TYPE_ARRAY ||
        implement->receiver->kind == FREYA_TYPE_MAP ||
        implement->receiver->kind == FREYA_TYPE_SET) {
        return receiver->kind == implement->receiver->kind &&
               freya_checker_unify_receiver_pattern(
                   checker, implement, receiver, args_out);
    }
    if (implement->type_params.count == 0) {
        return freya_type_equal(implement->receiver, receiver);
    }
    if (implement->receiver->kind != receiver->kind ||
        implement->receiver->struct_name == NULL ||
        receiver->struct_name == NULL ||
        strcmp(implement->receiver->struct_name,
               receiver->struct_name) != 0 ||
        receiver->type_args.count !=
            implement->type_params.count) {
        return 0;
    }
    for (i = 0; i < receiver->type_args.count; i++) {
        FREYA_VEC_PUSH(checker->arena, args_out, FreyaType *,
                       *(FreyaType **)freya_vec_get(
                           &receiver->type_args, i));
    }
    return 1;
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
        FreyaVec implement_args;
        if (strcmp(set_name, name) == 0 &&
            member->function->is_static == is_static &&
            receiver_matches(checker, member->implement,
                             receiver, &implement_args)) {
            FreyaOverloadCandidate candidate = *member;
            freya_vec_init(&candidate.type_args,
                           sizeof(FreyaType *));
            candidate.implement_args = implement_args;
            FREYA_VEC_PUSH(checker->arena, out,
                           FreyaOverloadCandidate, candidate);
        }
    }
    return out->count;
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
        arg->type_args.count == 0 && arg->args.count == 0 &&
        !(arg->bare_builtin_variant &&
          freya_checker_find_symbol(checker, "None") != NULL)) {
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
   0 exact, -1 inapplicable. Deferred arguments score from
   their shape. */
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
            return -1;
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
                                  "Maybe") == 0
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
                FreyaType *member_type;
                /* The same selection as a function value:
                   type arguments pick generic members of that
                   arity, none pick non-generic members, and
                   the member type is substituted. */
                if (arg->type_args.count == 0 &&
                    candidate->function->type_params.count != 0) {
                    continue;
                }
                if (arg->type_args.count > 0 &&
                    candidate->function->type_params.count !=
                        arg->type_args.count) {
                    continue;
                }
                member_type = freya_checker_function_type(
                    checker, candidate->function,
                    arg->type_args.count > 0 ? &arg->type_args
                                             : NULL);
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
    return -1;
}

typedef struct {
    FreyaOverloadCandidate *candidate;
    FreyaExpr **slots; /* per parameter, NULL for a default */
    int *scores;       /* per argument position in slots */
    FreyaType **param_types; /* substituted, per parameter */
    FreyaType *variadic_type; /* substituted element type */
    FreyaVec combined_params;
    FreyaVec combined_args;
    size_t param_count;
    int eligible;
    int bound_ok;
    int applicable;
} Scored;

/* Whether a candidate can be selected by this call, and the
   combined type arguments it would be instantiated with.
   A free call without type arguments selects only
   non-generic members and a call with type arguments only
   generic members of that arity. An instance call without
   type arguments selects only method-non-generic members,
   taking the implement arguments from the receiver; with
   type arguments the combined implement-first arity must
   match and the implement prefix must equal the receiver
   arguments. A static call always supplies the class type
   arguments. */
static int candidate_eligible(FreyaChecker *checker,
                              FreyaExpr *expr,
                              const FreyaType *receiver,
                              int is_static,
                              const FreyaOverloadCandidate *candidate,
                              FreyaVec *combined_args) {
    size_t implement_arity = candidate->implement == NULL
                                 ? 0
                                 : candidate->implement
                                       ->type_params.count;
    size_t function_arity = candidate->function->type_params.count;
    size_t supplied = expr->type_args.count;
    size_t i;
    freya_vec_init(combined_args, sizeof(FreyaType *));
    if (receiver == NULL) {
        if (supplied == 0) {
            return function_arity == 0;
        }
        if (function_arity != supplied) {
            return 0;
        }
        for (i = 0; i < supplied; i++) {
            FREYA_VEC_PUSH(checker->arena, combined_args,
                           FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &expr->type_args, i));
        }
        return 1;
    }
    if (is_static) {
        if (implement_arity + function_arity != supplied) {
            return 0;
        }
        for (i = 0; i < supplied; i++) {
            FREYA_VEC_PUSH(checker->arena, combined_args,
                           FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &expr->type_args, i));
        }
        return 1;
    }
    if (supplied == 0) {
        if (function_arity != 0 ||
            candidate->implement_args.count != implement_arity) {
            return 0;
        }
        for (i = 0; i < implement_arity; i++) {
            FREYA_VEC_PUSH(checker->arena, combined_args,
                           FreyaType *,
                           *(FreyaType **)freya_vec_get(
                               &candidate->implement_args, i));
        }
        return 1;
    }
    if (implement_arity + function_arity != supplied ||
        candidate->implement_args.count != implement_arity) {
        return 0;
    }
    for (i = 0; i < implement_arity; i++) {
        FreyaType *want = *(FreyaType **)freya_vec_get(
            &candidate->implement_args, i);
        FreyaType *given =
            *(FreyaType **)freya_vec_get(&expr->type_args, i);
        if (!freya_type_equal(want, given)) {
            return 0;
        }
    }
    for (i = 0; i < supplied; i++) {
        FREYA_VEC_PUSH(checker->arena, combined_args, FreyaType *,
                       *(FreyaType **)freya_vec_get(
                           &expr->type_args, i));
    }
    return 1;
}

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
        if (only_applicable &&
            !(scored[i].applicable && scored[i].bound_ok)) {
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
   types for deferred arguments, and the argument list is
   rewritten into parameter order. Returns
   the chosen candidate, or NULL after an ambiguous or
   no-match diagnostic listing the candidates. */
const FreyaOverloadCandidate *freya_checker_resolve_overload(
    FreyaChecker *checker, FreyaExpr *expr,
    FreyaVec *candidates, const char *display_name,
    const FreyaType *receiver, int is_static) {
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
    FreyaOverloadCandidate *chosen = NULL;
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
            (FreyaOverloadCandidate *)freya_vec_get(candidates, i);
        scored[i].eligible = candidate_eligible(
            checker, expr, receiver, is_static, scored[i].candidate,
            &scored[i].combined_args);
        combined_params(checker, scored[i].candidate->function,
                        scored[i].candidate->implement,
                        &scored[i].combined_params);
        scored[i].bound_ok =
            scored[i].eligible &&
            freya_checker_bounds_satisfied(
                checker, &scored[i].combined_params,
                &scored[i].combined_args);
        scored[i].applicable =
            scored[i].eligible && map_args(checker, expr, &scored[i]);
        if (!scored[i].applicable) {
            continue;
        }
        function = scored[i].candidate->function;
        offset = param_offset(function, scored[i].candidate->implement);
        scored[i].param_types = (FreyaType **)freya_arena_alloc(
            checker->arena,
            (scored[i].param_count == 0 ? 1 : scored[i].param_count) *
                sizeof *scored[i].param_types);
        for (j = 0; j < scored[i].param_count; j++) {
            const FreyaType *written =
                param_at(function, offset + j)->type;
            scored[i].param_types[j] =
                scored[i].combined_args.count > 0
                    ? freya_checker_substitute_type(
                          checker, written, &scored[i].combined_params,
                          &scored[i].combined_args)
                    : (FreyaType *)written;
        }
        if (function->params.count > offset &&
            param_at(function, function->params.count - 1)
                ->is_variadic) {
            const FreyaType *written =
                param_at(function, function->params.count - 1)->type;
            scored[i].variadic_type =
                scored[i].combined_args.count > 0
                    ? freya_checker_substitute_type(
                          checker, written, &scored[i].combined_params,
                          &scored[i].combined_args)
                    : (FreyaType *)written;
        }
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
                scored[i].param_types[j]);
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
            const FreyaType *elem = scored[i].variadic_type;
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
        if (!scored[i].applicable || !scored[i].bound_ok) {
            continue;
        }
        for (j = 0; j < candidates->count && !dominated; j++) {
            size_t k;
            int all_le = 1;
            int any_lt = 0;
            if (j == i || !scored[j].applicable ||
                !scored[j].bound_ok ||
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
            int bound_failures = 0;
            for (i = 0; i < candidates->count; i++) {
                if (scored[i].applicable && !scored[i].bound_ok) {
                    bound_failures++;
                }
            }
            if (bound_failures > 0) {
                /* An applicable candidate exists but its
                   bounds fail: name the bound instead of a
                   bare no-match. */
                for (i = 0; i < candidates->count; i++) {
                    if (scored[i].applicable &&
                        !scored[i].bound_ok) {
                        freya_checker_check_bounds(
                            checker, &scored[i].combined_params,
                            &scored[i].combined_args, expr->span,
                            display_name);
                    }
                }
            } else {
                const char *note = "";
                int any_eligible = 0;
                int any_generic = 0;
                for (i = 0; i < candidates->count; i++) {
                    if (scored[i].eligible) {
                        any_eligible = 1;
                    }
                    if (scored[i].candidate->function
                                ->type_params.count > 0 ||
                        (scored[i].candidate->implement != NULL &&
                         scored[i].candidate->implement
                                     ->type_params.count > 0)) {
                        any_generic = 1;
                    }
                }
                if (!any_eligible && expr->type_args.count == 0 &&
                    any_generic && !is_static) {
                    note = "; generic candidates require explicit "
                           "type arguments";
                } else if (!any_eligible &&
                           expr->type_args.count > 0 && !is_static) {
                    note = "; type arguments select generic "
                           "candidates of matching arity, and "
                           "method type arguments start with the "
                           "receiver type arguments";
                }
                freya_checker_diag(
                    checker, expr->span,
                    FREYA_DIAG_OVERLOAD_NO_MATCH,
                    "no overload of '%s' matches the argument "
                    "types; candidates are %s%s",
                    display_name,
                    candidate_list(checker, candidates, scored, 0),
                    note);
            }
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
    chosen->type_args = scored[chosen_at].combined_args;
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
                freya_checker_check_expr(
                    checker, clone,
                    scored[chosen_at].param_types[j]);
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
                    checker, arg,
                    scored[chosen_at].param_types[j]);
                freya_checker_expect_type(
                    checker, arg->span,
                    scored[chosen_at].param_types[j], actual,
                    "argument type mismatch");
            }
            if (param->is_reference) {
                freya_checker_reference_kind_allowed(
                    checker, scored[chosen_at].param_types[j],
                    arg->span, "a reference parameter");
                freya_checker_mark_reference_place(
                    checker, arg,
                    scored[chosen_at].param_types[j], 0,
                    "an argument to a reference parameter");
            }
            FREYA_VEC_PUSH(checker->arena, &ordered, FreyaExpr *,
                           arg);
        }
        if (function->params.count > offset &&
            param_at(function, function->params.count - 1)
                ->is_variadic) {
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
                    FreyaType *actual =
                        freya_checker_check_expr(
                            checker, arg,
                            scored[chosen_at].variadic_type);
                    freya_checker_expect_type(
                        checker, arg->span,
                        scored[chosen_at].variadic_type, actual,
                        "argument type mismatch");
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

/* Function-as-value selection: type arguments select the
   generic members of that arity and no type arguments the
   non-generic members; among those, the expected Function
   type picks the one member whose substituted type it
   equals. A single eligible member needs no expected type.
   Returns the member, or NULL after a diagnostic listing
   the set. */
const FreyaOverloadCandidate *freya_checker_select_overload_value(
    FreyaChecker *checker, FreyaExpr *expr,
    FreyaVec *candidates, const char *display_name,
    FreyaType *expected) {
    size_t i;
    FreyaOverloadCandidate *match = NULL;
    size_t match_count = 0;
    size_t eligible_count = 0;
    for (i = 0; i < candidates->count; i++) {
        FreyaOverloadCandidate *candidate =
            (FreyaOverloadCandidate *)freya_vec_get(candidates, i);
        FreyaVec combined_args;
        FreyaType *member_type;
        if (!candidate_eligible(checker, expr, NULL, 0, candidate,
                                &combined_args)) {
            continue;
        }
        eligible_count++;
        candidate->type_args = combined_args;
        if (expected == NULL ||
            expected->kind != FREYA_TYPE_FUNCTION) {
            match = candidate;
            match_count++;
            continue;
        }
        member_type = freya_checker_function_type(
            checker, candidate->function,
            combined_args.count > 0 ? &combined_args : NULL);
        if (freya_type_equal(member_type, expected)) {
            match = candidate;
            match_count++;
        }
    }
    if (expected != NULL && expected->kind == FREYA_TYPE_FUNCTION &&
        match_count == 0) {
        char expected_name[192];
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_OVERLOAD_NO_MATCH,
            "no overload of '%s' has type %s; candidates are %s",
            display_name,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            candidate_list(checker, candidates, NULL, 0));
        return NULL;
    }
    if (match_count != 1) {
        freya_checker_diag(
            checker, expr->span, FREYA_DIAG_OVERLOAD_AMBIGUOUS,
            "'%s' is an overload set and cannot be used as a "
            "value without an expected Function type; "
            "candidates are %s",
            display_name,
            candidate_list(checker, candidates, NULL, 0));
        (void)eligible_count;
        return NULL;
    }
    {
        FreyaVec params;
        combined_params(checker, match->function, match->implement,
                        &params);
        if (!freya_checker_bounds_satisfied(checker, &params,
                                            &match->type_args)) {
            freya_checker_check_bounds(checker, &params,
                                       &match->type_args,
                                       expr->span, display_name);
            return NULL;
        }
    }
    return match;
}
