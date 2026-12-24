#include "checker/internal.h"
#include "freya/c_layout.h"

FreyaType *freya_checker_make_type(FreyaChecker *checker, FreyaTypeKind kind,
                            FreyaSpan span) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(checker->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}

FreyaType *freya_checker_error_type(FreyaChecker *checker, FreyaSpan span) {
    return freya_checker_make_type(checker, FREYA_TYPE_ERROR, span);
}

static size_t edit_distance(const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    size_t previous[128];
    size_t current[128];
    size_t i;
    size_t j;
    if (la > 127 || lb > 127) {
        return 1000;
    }
    for (j = 0; j <= lb; j++) {
        previous[j] = j;
    }
    for (i = 1; i <= la; i++) {
        current[0] = i;
        for (j = 1; j <= lb; j++) {
            size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            size_t best = previous[j] + 1;
            if (current[j - 1] + 1 < best) {
                best = current[j - 1] + 1;
            }
            if (previous[j - 1] + cost < best) {
                best = previous[j - 1] + cost;
            }
            current[j] = best;
        }
        memcpy(previous, current, (lb + 1) * sizeof *previous);
    }
    return previous[lb];
}

const char *freya_checker_suggest_name(FreyaChecker *checker,
                                       const char *name) {
    const char *best = NULL;
    /* A suggestion must be closer than the name is long, so a
       one-letter typo never "suggests" an unrelated letter. */
    size_t best_distance = strlen(name) < 3 ? strlen(name) : 3;
    size_t i;
    for (i = 0; i < checker->symbols.count; i++) {
        const FreyaCheckerSymbol *symbol =
            (const FreyaCheckerSymbol *)freya_vec_get(
                &checker->symbols, i);
        size_t distance;
        if (symbol->name == NULL) {
            continue;
        }
        distance = edit_distance(name, symbol->name);
        if (distance < best_distance) {
            best_distance = distance;
            best = symbol->name;
        }
    }
    for (i = 0; i < checker->program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &checker->program->functions, i);
        size_t distance;
        if (function->name == NULL) {
            continue;
        }
        distance = edit_distance(name, function->name);
        if (distance < best_distance) {
            best_distance = distance;
            best = function->name;
        }
    }
    return best;
}

const char *freya_checker_suggest_candidate(
    const char *name, const char *const *candidates, size_t count) {
    const char *best = NULL;
    size_t best_distance;
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    best_distance = strlen(name) < 3 ? strlen(name) : 3;
    for (i = 0; i < count; i++) {
        size_t distance;
        if (candidates[i] == NULL ||
            strcmp(candidates[i], name) == 0) {
            continue;
        }
        distance = edit_distance(name, candidates[i]);
        if (distance < best_distance) {
            best_distance = distance;
            best = candidates[i];
        }
    }
    return best;
}

const char *freya_checker_suggest_type(FreyaChecker *checker,
                                       const char *name) {
    static const char *const BUILTINS[] = {
        "int", "float", "i32", "u32", "u64", "f32", "char",
        "bool", "string", "void", "Option", "Result", "Map",
        "Set", "Future", "Task", "Channel", "JoinHandle",
        "Callback", "Iterator", "Function",
    };
    const char *best = freya_checker_suggest_candidate(
        name, BUILTINS, sizeof BUILTINS / sizeof BUILTINS[0]);
    size_t best_distance =
        best != NULL ? edit_distance(name, best)
                     : (strlen(name) < 3 ? strlen(name) : 3);
    size_t i;
    const FreyaVec *decls[4];
    decls[0] = &checker->program->structs;
    decls[1] = &checker->program->enums;
    decls[2] = &checker->program->traits;
    decls[3] = &checker->program->aliases;
    for (i = 0; i < checker->program->structs.count; i++) {
        const char *candidate =
            ((const FreyaStructDecl *)freya_vec_get(decls[0], i))
                ->name;
        size_t distance =
            candidate != NULL ? edit_distance(name, candidate) : 1000;
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    for (i = 0; i < checker->program->enums.count; i++) {
        const char *candidate =
            ((const FreyaEnumDecl *)freya_vec_get(decls[1], i))->name;
        size_t distance =
            candidate != NULL ? edit_distance(name, candidate) : 1000;
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    for (i = 0; i < checker->program->traits.count; i++) {
        const char *candidate =
            ((const FreyaTraitDecl *)freya_vec_get(decls[2], i))->name;
        size_t distance =
            candidate != NULL ? edit_distance(name, candidate) : 1000;
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    for (i = 0; i < checker->program->aliases.count; i++) {
        const char *candidate =
            ((const FreyaAliasDecl *)freya_vec_get(decls[3], i))->name;
        size_t distance =
            candidate != NULL ? edit_distance(name, candidate) : 1000;
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    return best;
}

void freya_checker_diag(FreyaChecker *checker, FreyaSpan span,
                        FreyaDiagCode code, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add(checker->arena, checker->diags, span, code, "%s",
                   buffer);
}

void freya_checker_diag_ex(FreyaChecker *checker, FreyaSpan span,
                           FreyaDiagCode code, const char *label,
                           const char *help, const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add_ex(checker->arena, checker->diags, span, code,
                      label, help, "%s", buffer);
}

void freya_checker_diag_expected(FreyaChecker *checker, FreyaSpan span,
                                 FreyaDiagCode code,
                                 const char *expected,
                                 const char *found,
                                 const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add_expected(checker->arena, checker->diags, span, code,
                            expected, found, NULL, NULL, "%s", buffer);
}

void freya_checker_diag_immutable(FreyaChecker *checker,
                                  FreyaSpan span, const char *name,
                                  const char *format, ...) {
    char buffer[512];
    char help[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    snprintf(help, sizeof help,
             "declare '%s' with 'mutable var' to allow mutation, "
             "as in 'mutable var %s: type = value'",
             name, name);
    freya_diag_add_ex(checker->arena, checker->diags, span,
                      FREYA_DIAG_MUTABILITY_IMMUTABLE,
                      "immutable binding", help, "%s", buffer);
}

void freya_checker_diag_missing_annotation(
    FreyaChecker *checker, FreyaSpan span, const char *what,
    const FreyaType *found, const char *example_prefix,
    const char *example_suffix) {
    char type_buffer[160];
    char help[384];
    const char *type_name = "type";
    if (found != NULL && found->kind != FREYA_TYPE_ERROR) {
        type_name = freya_type_name(found, type_buffer,
                                    sizeof type_buffer);
    }
    snprintf(help, sizeof help,
             "write '%s: %s%s'; type annotations are required "
             "outside concise mode",
             example_prefix, type_name, example_suffix);
    if (found != NULL && found->kind != FREYA_TYPE_ERROR) {
        char found_text[192];
        snprintf(found_text, sizeof found_text,
                 "an unannotated value of type %s", type_name);
        freya_diag_add_expected(
            checker->arena, checker->diags, span,
            FREYA_DIAG_TYPE_MISSING_ANNOTATION,
            "an explicit type annotation", found_text,
            "missing type annotation", help,
            "missing type annotation for %s: expected an explicit "
            "type annotation, found an unannotated value of type %s",
            what, type_name);
    } else {
        freya_diag_add_expected(
            checker->arena, checker->diags, span,
            FREYA_DIAG_TYPE_MISSING_ANNOTATION,
            "an explicit type annotation", "none",
            "missing type annotation", help,
            "missing type annotation for %s: expected an explicit "
            "type annotation, found none",
            what);
    }
}

/* Unknown-type diagnostic with a did-you-mean help line when
   a declared or builtin type name is close. */
static void diag_unknown_type(FreyaChecker *checker, FreyaSpan span,
                              const char *name) {
    const char *suggestion =
        freya_checker_suggest_type(checker, name);
    char help[192];
    if (suggestion != NULL) {
        snprintf(help, sizeof help, "did you mean '%s'?",
                 suggestion);
        freya_checker_diag_ex(checker, span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown type", help,
                              "unknown type '%s'; did you mean "
                              "'%s'?",
                              name, suggestion);
    } else {
        freya_checker_diag_ex(checker, span,
            FREYA_DIAG_NAME_UNKNOWN_TYPE, "unknown type", NULL,
                              "unknown type '%s'", name);
    }
}

const FreyaFunction *freya_checker_find_function(const FreyaChecker *checker,
                                          const char *name) {
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < checker->program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &checker->program->functions, i);
        if (function->name == name ||
            (function->name != NULL && name != NULL &&
             strcmp(function->name, name) == 0)) {
            return function;
        }
    }
    return NULL;
}

const FreyaStructDecl *freya_checker_find_struct(const FreyaChecker *checker,
                                          const char *name) {
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < checker->program->structs.count; i++) {
        const FreyaStructDecl *decl = (const FreyaStructDecl *)freya_vec_get(
            &checker->program->structs, i);
        if (decl->name == name ||
            (decl->name != NULL && name != NULL &&
             strcmp(decl->name, name) == 0)) {
            return decl;
        }
    }
    return NULL;
}

const FreyaEnumDecl *freya_checker_find_enum(const FreyaChecker *checker,
                                      const char *name) {
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < checker->program->enums.count; i++) {
        const FreyaEnumDecl *decl = (const FreyaEnumDecl *)freya_vec_get(
            &checker->program->enums, i);
        if (decl->name == name ||
            (decl->name != NULL && name != NULL &&
             strcmp(decl->name, name) == 0)) {
            return decl;
        }
    }
    return NULL;
}

int freya_checker_member_accessible(const FreyaChecker *checker,
                                    const char *decl_name, int is_pub) {
    if (is_pub) {
        return 1;
    }
    return checker->current_class_name != NULL && decl_name != NULL &&
           strcmp(checker->current_class_name, decl_name) == 0;
}

static int same_module(const char *a, const char *b) {
    if (a == NULL || b == NULL) {
        return a == b;
    }
    return strcmp(a, b) == 0;
}

int freya_checker_field_accessible(const FreyaChecker *checker,
                                   const FreyaStructDecl *decl,
                                   int is_pub) {
    if (is_pub) {
        return 1;
    }
    if (decl->is_class) {
        return freya_checker_member_accessible(checker, decl->name,
                                               is_pub);
    }
    return same_module(decl->file, checker->current_file);
}

int freya_checker_method_accessible(const FreyaChecker *checker,
                                    const FreyaImplDecl *impl,
                                    const FreyaFunction *method,
                                    const char *receiver_name) {
    if (method->is_pub) {
        return 1;
    }
    if (method->is_class_member) {
        return freya_checker_member_accessible(checker, receiver_name,
                                               method->is_pub);
    }
    return same_module(impl->file != NULL ? impl->file : method->file,
                       checker->current_file);
}

void freya_checker_diag_private_member(FreyaChecker *checker,
                                       FreyaSpan span, const char *kind,
                                       const char *decl_name,
                                       const char *member_name,
                                       int is_class) {
    const char *short_decl = decl_name == NULL ? "?" : decl_name;
    const char *dot = strrchr(short_decl, '.');
    if (dot != NULL) {
        short_decl = dot + 1;
    }
    if (is_class) {
        freya_checker_diag_ex(
            checker, span, FREYA_DIAG_PRIVACY_PRIVATE, "private member",
            "declare the member 'public' or access it from inside "
            "the class body",
            "%s '%s' of class '%s' is private; declare it public "
            "or access it from inside the class body",
            kind, member_name, short_decl);
    } else {
        freya_checker_diag_ex(
            checker, span, FREYA_DIAG_PRIVACY_PRIVATE, "private member",
            "declare the member 'public' or access it from inside "
            "the declaring module",
            "%s '%s' of struct '%s' is private; declare it public "
            "or access it from inside the declaring module",
            kind, member_name, short_decl);
    }
}

int freya_checker_is_builtin_name(const char *name) {
    return strcmp(name, "print") == 0 || strcmp(name, "len") == 0 ||
           strcmp(name, "int") == 0 || strcmp(name, "float") == 0 ||
           strcmp(name, "assert") == 0 ||
           strcmp(name, "assert_eq") == 0 ||
           strcmp(name, "assert_ne") == 0 ||
           strcmp(name, "assert_true") == 0 ||
           strcmp(name, "assert_false") == 0 ||
           strcmp(name, "abs") == 0 ||
           strcmp(name, "min") == 0 || strcmp(name, "max") == 0 ||
           strcmp(name, "sqrt") == 0 || strcmp(name, "floor") == 0 ||
           strcmp(name, "ceil") == 0 || strcmp(name, "pow") == 0 || strcmp(name, "i32") == 0 ||
           strcmp(name, "u32") == 0 || strcmp(name, "u64") == 0 ||
           strcmp(name, "f32") == 0 || strcmp(name, "char") == 0;
}

const FreyaConstDecl *freya_checker_find_const(const FreyaChecker *checker,
                                               const char *name) {
    size_t i;
    for (i = 0; i < checker->program->constants.count; i++) {
        const FreyaConstDecl *decl = (const FreyaConstDecl *)freya_vec_get(
            &checker->program->constants, i);
        if (decl->name == name ||
            (decl->name != NULL && name != NULL &&
             strcmp(decl->name, name) == 0)) return decl;
    }
    return NULL;
}

FreyaType *freya_checker_clone_type(FreyaChecker *checker, const FreyaType *type) {
    FreyaVec empty_params; FreyaVec empty_args;
    freya_vec_init(&empty_params, sizeof(FreyaTypeParam));
    freya_vec_init(&empty_args, sizeof(FreyaType *));
    return freya_checker_substitute_type(checker, type, &empty_params, &empty_args);
}

static int is_type_param_in(const FreyaVec *params, const char *name) {
    size_t i;
    if (params == NULL || name == NULL) {
        return 0;
    }
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (strcmp(param->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

int freya_checker_is_type_param(const FreyaChecker *checker, const char *name) {
    return is_type_param_in(checker->type_params, name) ||
           is_type_param_in(checker->extra_type_params, name);
}

/* Clones a type replacing type parameters with type arguments. */
FreyaType *freya_checker_substitute_type(FreyaChecker *checker, const FreyaType *type,
                                  const FreyaVec *params,
                                  const FreyaVec *args) {
    FreyaType *result;
    size_t i;
    if (type == NULL) {
        /* An omitted annotation that a diagnostic already
           named; substitution preserves the absence instead
           of dereferencing it. */
        return NULL;
    }
    if (type->kind == FREYA_TYPE_PARAM ||
        (type->kind == FREYA_TYPE_STRUCT && type->module_alias == NULL &&
         type->type_args.count == 0)) {
        for (i = 0; i < params->count && i < args->count; i++) {
            const FreyaTypeParam *param =
                (const FreyaTypeParam *)freya_vec_get(params, i);
            if (type->struct_name != NULL &&
                strcmp(param->name, type->struct_name) == 0) {
                return *(FreyaType **)freya_vec_get(args, i);
            }
        }
    if (type->kind == FREYA_TYPE_PARAM) {
            /* Arena-owned and never mutated after parsing; the
               clone shares the node instead of copying it. */
            return (FreyaType *)type;
        }
    }
    result = freya_checker_make_type(checker, type->kind, type->span);
    result->struct_name = type->struct_name;
    result->module_alias = type->module_alias;
    if (type->elem != NULL) {
        result->elem = freya_checker_substitute_type(checker, type->elem, params, args);
    }
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = freya_checker_substitute_type(
            checker, *(FreyaType **)freya_vec_get(&type->type_args, i),
            params, args);
        FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                       arg);
    }
    for (i = 0; i < type->params.count; i++) {
        FreyaType *arg = freya_checker_substitute_type(
            checker, *(FreyaType **)freya_vec_get(&type->params, i),
            params, args);
        FREYA_VEC_PUSH(checker->arena, &result->params, FreyaType *, arg);
    }
    if (type->return_type != NULL) {
        result->return_type = freya_checker_substitute_type(
            checker, type->return_type, params, args);
    }
    return result;
}

/* Validates that a type refers to declared structs and that void appears
   only where allow_void is set (function return types). */
void freya_checker_validate_type(FreyaChecker *checker, FreyaType *type, int allow_void,
                          const char *context) {
    size_t i;
    if (type == NULL) {
        return;
    }
    if ((type->kind == FREYA_TYPE_STRUCT ||
         type->kind == FREYA_TYPE_ENUM ||
         type->kind == FREYA_TYPE_DYN ||
         type->kind == FREYA_TYPE_PARAM) &&
        type->struct_name != NULL &&
        strcmp(type->struct_name, "Function") == 0) {
        /* The parser diagnoses this in type position; a type
           built by a macro or a declaration probe lands here. */
        freya_checker_diag(
            checker, type->span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
            "'Function' is reserved for the function type "
            "Function(A) -> B and cannot name another type");
        type->kind = FREYA_TYPE_ERROR;
        return;
    }
    if (type->kind == FREYA_TYPE_VOID && !allow_void) {
        freya_checker_diag(checker, type->span,
            FREYA_DIAG_TYPE_MISMATCH,
            "void is not a valid type for %s", context);
        return;
    }
    if (type->kind == FREYA_TYPE_FUNCTION) {
        for (i = 0; i < type->params.count; i++) {
            freya_checker_validate_type(checker,
                *(FreyaType **)freya_vec_get(&type->params, i), 0,
                "a function parameter type");
        }
        freya_checker_validate_type(checker, type->return_type, 1,
                                    "a function return type");
        return;
    }
    if (type->kind == FREYA_TYPE_ITERATOR ||
        type->kind == FREYA_TYPE_FUTURE ||
        type->kind == FREYA_TYPE_TASK ||
        type->kind == FREYA_TYPE_CHANNEL ||
        type->kind == FREYA_TYPE_JOIN_HANDLE) {
        /* Future<void> and Task<void> are valid: the element may
           be void even where a bare void would not be. */
        freya_checker_validate_type(checker, type->elem, 1, context);
        return;
    }
    if (type->kind == FREYA_TYPE_PTR) {
        return;
    }
    if (type->kind == FREYA_TYPE_CALLBACK) {
        /* Callback<F> is a persistent C callback: F must be a
           function type whose parameters and result have C ABI
           mappings. A type parameter defers the check to the
           instantiation, which validates the substituted type. */
        freya_checker_validate_type(checker, type->elem, 0, context);
        if (type->elem->kind != FREYA_TYPE_FUNCTION &&
            type->elem->kind != FREYA_TYPE_PARAM &&
            type->elem->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(
                checker, type->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                "Callback requires a function type argument, "
                "found %s",
                freya_type_name(type->elem, name_buffer,
                                sizeof name_buffer));
        } else if (type->elem->kind == FREYA_TYPE_FUNCTION &&
                   !freya_checker_extern_type_ok(type->elem, 0)) {
            char name_buffer[160];
            freya_checker_diag(
                checker, type->span, FREYA_DIAG_FFI_SIGNATURE,
                "Callback signature %s has no C ABI mapping; "
                "parameters and result must be int, i32, u32, "
                "u64, float, f32, bool, char, string, ptr, or "
                "void (result only), at most 6 parameters",
                freya_type_name(type->elem, name_buffer,
                                sizeof name_buffer));
        }
        return;
    }
    if (type->kind == FREYA_TYPE_DYN) {
        freya_checker_validate_dyn_type(checker, type);
        return;
    }
    if (type->kind == FREYA_TYPE_MAP ||
        type->kind == FREYA_TYPE_SET) {
        size_t expected = type->kind == FREYA_TYPE_MAP ? 2 : 1;
        if (type->type_args.count != expected) {
            freya_checker_diag(
                checker, type->span,
                    FREYA_DIAG_ARG_COUNT, "%s requires %zu type "
                "argument(s), found %zu",
                type->kind == FREYA_TYPE_MAP ? "Map" : "Set", expected,
                type->type_args.count);
            return;
        }
        for (i = 0; i < type->type_args.count; i++) {
            freya_checker_validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&type->type_args, i), 0,
                "a type argument");
        }
        {
            FreyaType *key =
                *(FreyaType **)freya_vec_get(&type->type_args, 0);
            if (key->kind != FREYA_TYPE_ERROR &&
                !freya_checker_type_is_hashable(checker, key)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, key->span, FREYA_DIAG_TYPE_BOUND,
                    "type %s is not hashable and cannot be a %s; "
                    "hashable types are int, i32, u32, u64, bool, "
                    "char, string, range, tuples of hashable types, "
                    "enums with hashable payloads, and type "
                    "parameters bounded by Hash",
                    freya_type_name(key, name_buffer,
                                    sizeof name_buffer),
                    type->kind == FREYA_TYPE_MAP ? "map key"
                                                 : "set element");
            }
        }
        return;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        if (type->params.count == 0) {
            freya_checker_diag(checker, type->span, FREYA_DIAG_TYPE_MISMATCH,
                               "tuple type must have at least one element");
        }
        for (i = 0; i < type->params.count; i++) {
            freya_checker_validate_type(
                checker, *(FreyaType **)freya_vec_get(&type->params, i), 0,
                "a tuple element");
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL &&
        type->type_args.count == 0) {
        size_t a;
        for (a = 0; a < checker->program->aliases.count; a++) {
            const FreyaAliasDecl *alias = (const FreyaAliasDecl *)freya_vec_get(
                &checker->program->aliases, a);
            if (alias->name != NULL &&
                strcmp(alias->name, type->struct_name) == 0) {
                size_t s;
                FreyaType *expanded;
                for (s = 0; s < checker->alias_stack.count; s++) {
                    if (strcmp(*(const char **)freya_vec_get(
                                   &checker->alias_stack, s), alias->name) == 0) {
                        freya_checker_diag(checker, type->span,
                            FREYA_DIAG_TYPE_RECURSIVE,
                            "type alias '%s' is recursive", alias->name);
                        type->kind = FREYA_TYPE_ERROR;
                        return;
                    }
                }
                FREYA_VEC_PUSH(checker->arena, &checker->alias_stack,
                               const char *, alias->name);
                expanded = freya_checker_clone_type(checker, alias->type);
                freya_checker_validate_type(checker, expanded, allow_void, context);
                checker->alias_stack.count--;
                *type = *expanded;
                return;
            }
        }
    }
    if (type->kind == FREYA_TYPE_PARAM) {
        if (!freya_checker_is_type_param(checker, type->struct_name)) {
            diag_unknown_type(checker, type->span,
                              type->struct_name == NULL
                                  ? "?"
                                  : type->struct_name);
            type->kind = FREYA_TYPE_ERROR;
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT &&
        type->module_alias == NULL &&
        freya_checker_find_enum(checker, type->struct_name) != NULL) {
        type->kind = FREYA_TYPE_ENUM;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaEnumDecl *decl;
        if (type->module_alias != NULL) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                 type->module_alias);
            return;
        }
        decl = freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) {
            diag_unknown_type(checker, type->span,
                              type->struct_name == NULL
                                  ? "?"
                                  : type->struct_name);
            type->kind = FREYA_TYPE_ERROR;
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "enum '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "generic enum '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 type->type_args.count);
        }
        for (i = 0; i < type->type_args.count; i++) {
            freya_checker_validate_type(checker,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          0, "a type argument");
        }
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &type->type_args, type->span,
                                   decl->name);
        if (!decl->is_builtin) {
            freya_checker_annotation_use_site(
                checker, type->span, &decl->annotations, "type",
                decl->name, decl->name);
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *decl;
        if (type->module_alias != NULL) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_MODULE_NOT_FOUND, "unknown module '%s'",
                 type->module_alias);
            return;
        }
        if (type->type_args.count == 0 &&
            freya_checker_is_type_param(checker, type->struct_name)) {
            type->kind = FREYA_TYPE_PARAM;
            return;
        }
        if (freya_checker_is_builtin_name(type->struct_name == NULL ? ""
                                                      : type->struct_name) ||
            (type->struct_name != NULL &&
             (strcmp(type->struct_name, "void") == 0 ||
              strcmp(type->struct_name, "bool") == 0 ||
              strcmp(type->struct_name, "string") == 0 ||
              strcmp(type->struct_name, "char") == 0))) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "'%s' is not a generic type",
                 type->struct_name);
            return;
        }
        decl = freya_checker_find_struct(checker, type->struct_name);
        if (decl == NULL) {
            if (freya_checker_find_trait(checker, type->struct_name) !=
                NULL) {
                freya_checker_diag(
                    checker, type->span, FREYA_DIAG_TYPE_BOUND,
                    "'%s' is a trait, not a type; use it as a bound, "
                    "as in <T: %s>, as a trait object, as in dyn %s, "
                    "or a concrete implementing type",
                    type->struct_name, type->struct_name,
                    type->struct_name);
            } else {
                diag_unknown_type(checker, type->span,
                                  type->struct_name == NULL
                                      ? "?"
                                      : type->struct_name);
                type->kind = FREYA_TYPE_ERROR;
            }
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT, "struct '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, type->span,
                FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                 "generic struct '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 type->type_args.count);
        }
        for (i = 0; i < type->type_args.count; i++) {
            freya_checker_validate_type(checker,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          0, "a type argument");
        }
        freya_checker_check_bounds(checker, &decl->type_params,
                                   &type->type_args, type->span,
                                   decl->name);
        if (!decl->is_builtin) {
            freya_checker_annotation_use_site(
                checker, type->span, &decl->annotations, "type",
                decl->name, decl->name);
        }
        return;
    }
    if (type->kind == FREYA_TYPE_ARRAY) {
        freya_checker_validate_type(checker, type->elem, 0, context);
    }
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL &&
        strcmp(type->struct_name, "Iterator") == 0) {
        freya_checker_diag(checker, type->span,
                           FREYA_DIAG_TYPE_ARGUMENT_COUNT,
                           "Iterator requires one element type: "
                           "Iterator<T>");
    }
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL &&
        (strcmp(type->struct_name, "Map") == 0 ||
         strcmp(type->struct_name, "Set") == 0)) {
        freya_checker_diag(checker, type->span, FREYA_DIAG_TYPE_ARGUMENT_COUNT,
            "%s requires explicit type arguments: %s",
            type->struct_name,
            strcmp(type->struct_name, "Map") == 0 ? "Map<K, V>"
                                                  : "Set<T>");
    }
}

static void expect_type(FreyaChecker *checker, FreyaSpan span,
                        const FreyaType *expected,
                        const FreyaType *actual,
                        const char *context,
                        int allow_callback) {
    char expected_name[160];
    char actual_name[160];
    if (expected->kind == FREYA_TYPE_ERROR ||
        actual->kind == FREYA_TYPE_ERROR) {
        return;
    }
    if (expected->kind == FREYA_TYPE_FUNCTION &&
        actual->kind == FREYA_TYPE_CALLBACK && actual->elem != NULL &&
        freya_type_equal(expected, actual->elem)) {
        if (allow_callback) {
            /* A persistent callback handle fills an extern
               callback parameter; the handle keeps its own
               lifetime and C receives its slot trampoline. */
            return;
        }
        freya_checker_diag_expected(
            checker, span, FREYA_DIAG_FFI_SIGNATURE,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            freya_type_name(actual, actual_name,
                            sizeof actual_name),
            "%s: expected %s, found %s; a Callback handle is "
            "not a Freya function value and can only fill an "
            "extern callback parameter directly",
            context,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            freya_type_name(actual, actual_name,
                            sizeof actual_name));
        return;
    }
    if (!freya_type_equal(expected, actual)) {
        freya_checker_diag_expected(
            checker, span, FREYA_DIAG_TYPE_MISMATCH,
            freya_type_name(expected, expected_name,
                            sizeof expected_name),
            freya_type_name(actual, actual_name,
                            sizeof actual_name),
            "%s: expected %s, found %s", context, expected_name,
            actual_name);
    }
}

void freya_checker_expect_type(FreyaChecker *checker, FreyaSpan span,
                        const FreyaType *expected, const FreyaType *actual,
                        const char *context) {
    expect_type(checker, span, expected, actual, context, 0);
}

void freya_checker_expect_extern_arg(FreyaChecker *checker,
                                     FreyaSpan span,
                                     const FreyaType *expected,
                                     const FreyaType *actual) {
    expect_type(checker, span, expected, actual,
                "argument type mismatch", 1);
}

const FreyaCheckerSymbol *freya_checker_find_symbol(const FreyaChecker *checker, const char *name) {
    size_t i = checker->symbols.count;
    while (i > 0) {
        const FreyaCheckerSymbol *symbol;
        i--;
        symbol = (const FreyaCheckerSymbol *)freya_vec_get(&checker->symbols, i);
        if (symbol->name == name || strcmp(symbol->name, name) == 0) {
            return symbol;
        }
    }
    return NULL;
}

/* A source anonymous function captures only what its
   [capture ...] list names. The capture is still recorded so
   checking continues with the intended meaning and the
   diagnostic fires once per binding and function. */
static void diag_undeclared_capture(FreyaChecker *checker,
                                    FreyaExpr *lambda,
                                    const FreyaCheckerSymbol *symbol,
                                    FreyaSpan span, int enclosing) {
    char help[384];
    snprintf(help, sizeof help,
             "add '%s' to the capture list, as in 'anonymous "
             "function [capture %s] (...)', or write '[auto "
             "capture]' to capture every free variable the body "
             "uses%s",
             symbol->name, symbol->name,
             symbol->mutable
                 ? "; a 'mutable var' capture shares one cell, "
                   "so assignment inside is visible outside"
                 : "; a 'var' capture copies the value at "
                   "creation");
    freya_checker_diag_ex(
        checker, enclosing ? lambda->span : span, FREYA_DIAG_CAPTURE_UNDECLARED,
        "capture not declared", help,
        "%s captures '%s' without declaring it in the "
        "capture list",
        enclosing ? "an enclosing anonymous function"
                  : "the anonymous function",
        symbol->name);
}

const FreyaCheckerSymbol *freya_checker_lookup_symbol(FreyaChecker *checker,
                                                      const char *name,
                                                      FreyaSpan span) {
    const FreyaCheckerSymbol *symbol = freya_checker_find_symbol(checker, name);
    size_t depth;
    if (symbol == NULL) return NULL;
    if (symbol->mutable && symbol->captured_flag != NULL &&
        symbol->lambda_depth < checker->lambdas.count) {
        *symbol->captured_flag = 1;
    }
    for (depth = symbol->lambda_depth; depth < checker->lambdas.count; depth++) {
        FreyaExpr *lambda = *(FreyaExpr **)freya_vec_get(&checker->lambdas, depth);
        size_t i; int found = 0;
        for (i = 0; i < lambda->captures.count; i++) {
            if (strcmp(((FreyaCapture *)freya_vec_get(&lambda->captures, i))->name,
                       name) == 0) found = 1;
        }
        if (!found) {
            FreyaCapture capture;
            capture.name = symbol->name;
            capture.type = symbol->type;
            capture.is_mutable = symbol->mutable;
            FREYA_VEC_PUSH(checker->arena, &lambda->captures, FreyaCapture, capture);
            if (lambda->lambda != NULL &&
                lambda->lambda->capture_mode ==
                    FREYA_CAPTURE_EXPLICIT) {
                int declared = 0;
                for (i = 0;
                     i < lambda->lambda->declared_captures.count;
                     i++) {
                    if (strcmp(((FreyaCaptureDecl *)freya_vec_get(
                                    &lambda->lambda
                                         ->declared_captures,
                                    i))
                                   ->name,
                               name) == 0) {
                        declared = 1;
                    }
                }
                if (!declared) {
                    diag_undeclared_capture(
                        checker, lambda, symbol, span,
                        depth + 1 < checker->lambdas.count);
                }
            }
        }
    }
    return symbol;
}

void freya_checker_declare_symbol_flag(FreyaChecker *checker, const char *name,
                           FreyaType *type, int mutable, FreyaSpan span,
                           int *captured_flag) {
    size_t i;
    FreyaCheckerSymbol symbol;
    for (i = 0; i < checker->symbols.count; i++) {
        const FreyaCheckerSymbol *existing =
            (const FreyaCheckerSymbol *)freya_vec_get(&checker->symbols, i);
        if (existing->depth == checker->scope_depth &&
            strcmp(existing->name, name) == 0) {
            freya_checker_diag(checker, span,
                FREYA_DIAG_NAME_DUPLICATE,
                "'%s' is already declared in this scope",
                 name);
            return;
        }
    }
    symbol.name = name;
    symbol.type = type;
    symbol.mutable = mutable;
    symbol.depth = checker->scope_depth;
    symbol.lambda_depth = checker->lambdas.count;
    symbol.captured_flag = captured_flag;
    FREYA_VEC_PUSH(checker->arena, &checker->symbols, FreyaCheckerSymbol, symbol);
}

void freya_checker_declare_symbol(FreyaChecker *checker, const char *name,
                                  FreyaType *type, int mutable,
                                  FreyaSpan span) {
    freya_checker_declare_symbol_flag(checker, name, type, mutable, span, NULL);
}

size_t freya_checker_scope_enter(FreyaChecker *checker) {
    checker->scope_depth++;
    return checker->symbols.count;
}

void freya_checker_scope_leave(FreyaChecker *checker, size_t mark) {
    checker->symbols.count = mark;
    checker->scope_depth--;
}

