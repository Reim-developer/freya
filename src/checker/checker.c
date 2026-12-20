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
    size_t best_distance = 3;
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

void freya_checker_diag(FreyaChecker *checker, FreyaSpan span, const char *format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add(checker->arena, checker->diags, span, "%s", buffer);
}

const FreyaFunction *freya_checker_find_function(const FreyaChecker *checker,
                                          const char *name) {
    size_t i;
    for (i = 0; i < checker->program->functions.count; i++) {
        const FreyaFunction *function =
            (const FreyaFunction *)freya_vec_get(
                &checker->program->functions, i);
        if (function->name != NULL && strcmp(function->name, name) == 0) {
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
        if (decl->name != NULL && strcmp(decl->name, name) == 0) {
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
        if (decl->name != NULL && strcmp(decl->name, name) == 0) {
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

void freya_checker_diag_private_member(FreyaChecker *checker,
                                       FreyaSpan span, const char *kind,
                                       const char *decl_name,
                                       const char *member_name) {
    const char *short_decl = decl_name == NULL ? "?" : decl_name;
    const char *dot = strrchr(short_decl, '.');
    if (dot != NULL) {
        short_decl = dot + 1;
    }
    freya_checker_diag(
        checker, span,
        "%s '%s' of class '%s' is private; declare it pub or "
        "access it from inside the class body",
        kind, member_name, short_decl);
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
        if (decl->name != NULL && strcmp(decl->name, name) == 0) return decl;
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
    if (type->kind == FREYA_TYPE_VOID && !allow_void) {
        freya_checker_diag(checker, type->span, "void is not a valid type for %s", context);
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
    if (type->kind == FREYA_TYPE_DYN) {
        freya_checker_validate_dyn_type(checker, type);
        return;
    }
    if (type->kind == FREYA_TYPE_MAP ||
        type->kind == FREYA_TYPE_SET) {
        size_t expected = type->kind == FREYA_TYPE_MAP ? 2 : 1;
        if (type->type_args.count != expected) {
            freya_checker_diag(
                checker, type->span, "%s requires %zu type "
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
                    checker, key->span,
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
            freya_checker_diag(checker, type->span,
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
            freya_checker_diag(checker, type->span, "unknown type '%s'",
                 type->struct_name == NULL ? "?" : type->struct_name);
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
            freya_checker_diag(checker, type->span, "unknown module '%s'",
                 type->module_alias);
            return;
        }
        decl = freya_checker_find_enum(checker, type->struct_name);
        if (decl == NULL) {
            freya_checker_diag(checker, type->span, "unknown type '%s'",
                 type->struct_name == NULL ? "?" : type->struct_name);
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            freya_checker_diag(checker, type->span, "enum '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, type->span,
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
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *decl;
        if (type->module_alias != NULL) {
            freya_checker_diag(checker, type->span, "unknown module '%s'",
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
            freya_checker_diag(checker, type->span, "'%s' is not a generic type",
                 type->struct_name);
            return;
        }
        decl = freya_checker_find_struct(checker, type->struct_name);
        if (decl == NULL) {
            if (freya_checker_find_trait(checker, type->struct_name) !=
                NULL) {
                freya_checker_diag(
                    checker, type->span,
                    "'%s' is a trait, not a type; use it as a bound, "
                    "as in <T: %s>, as a trait object, as in dyn %s, "
                    "or a concrete implementing type",
                    type->struct_name, type->struct_name,
                    type->struct_name);
            } else {
                freya_checker_diag(checker, type->span,
                                   "unknown type '%s'",
                     type->struct_name == NULL ? "?" : type->struct_name);
            }
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            freya_checker_diag(checker, type->span, "struct '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            freya_checker_diag(checker, type->span,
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
        return;
    }
    if (type->kind == FREYA_TYPE_ARRAY) {
        freya_checker_validate_type(checker, type->elem, 0, context);
    }
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL &&
        strcmp(type->struct_name, "Iterator") == 0) {
        freya_checker_diag(checker, type->span,
            "Iterator requires one element type: Iterator<T>");
    }
    if (type->kind == FREYA_TYPE_STRUCT && type->struct_name != NULL &&
        (strcmp(type->struct_name, "Map") == 0 ||
         strcmp(type->struct_name, "Set") == 0)) {
        freya_checker_diag(checker, type->span,
            "%s requires explicit type arguments: %s",
            type->struct_name,
            strcmp(type->struct_name, "Map") == 0 ? "Map<K, V>"
                                                  : "Set<T>");
    }
}

void freya_checker_expect_type(FreyaChecker *checker, FreyaSpan span,
                        const FreyaType *expected, const FreyaType *actual,
                        const char *context) {
    char expected_name[160];
    char actual_name[160];
    if (expected->kind == FREYA_TYPE_ERROR ||
        actual->kind == FREYA_TYPE_ERROR) {
        return;
    }
    if (expected->kind == FREYA_TYPE_FUNCTION &&
        actual->kind == FREYA_TYPE_CALLBACK && actual->elem != NULL &&
        freya_type_equal(expected, actual->elem)) {
        /* A persistent callback handle fills a callback
           parameter; the handle keeps its own lifetime. */
        return;
    }
    if (!freya_type_equal(expected, actual)) {
        freya_checker_diag(checker, span, "%s: expected %s, found %s", context,
             freya_type_name(expected, expected_name, sizeof expected_name),
             freya_type_name(actual, actual_name, sizeof actual_name));
    }
}

const FreyaCheckerSymbol *freya_checker_find_symbol(const FreyaChecker *checker, const char *name) {
    size_t i = checker->symbols.count;
    while (i > 0) {
        const FreyaCheckerSymbol *symbol;
        i--;
        symbol = (const FreyaCheckerSymbol *)freya_vec_get(&checker->symbols, i);
        if (strcmp(symbol->name, name) == 0) {
            return symbol;
        }
    }
    return NULL;
}

const FreyaCheckerSymbol *freya_checker_lookup_symbol(FreyaChecker *checker,
                                                      const char *name) {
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
            capture.mutable = symbol->mutable;
            FREYA_VEC_PUSH(checker->arena, &lambda->captures, FreyaCapture, capture);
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
            freya_checker_diag(checker, span, "'%s' is already declared in this scope",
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

FreyaType *freya_checker_check_expr(FreyaChecker *checker, FreyaExpr *expr,
                             FreyaType *expected);

/* Checks an assignment target and returns its type. */
static FreyaType *check_target(FreyaChecker *checker, FreyaExpr *target) {
    FreyaExpr *root = target;
    const FreyaCheckerSymbol *symbol;
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        root = root->left;
    }
    if (root->kind != FREYA_EXPR_NAME) {
        freya_checker_diag(checker, target->span,
             "the left side of an assignment must start from a variable");
    }
    if (root->kind == FREYA_EXPR_NAME) {
        symbol = freya_checker_lookup_symbol(checker, root->text);
        if (symbol != NULL && !symbol->mutable) {
            freya_checker_diag(checker, target->span,
                 "cannot assign to '%s' because it is immutable; "
                 "declare it with var to allow assignment",
                 root->text);
        }
    }
    {
        FreyaType *type = freya_checker_check_expr(checker, target, NULL);
        FreyaExpr *step = target;
        while (step->kind == FREYA_EXPR_FIELD ||
               step->kind == FREYA_EXPR_INDEX) {
            if (step->kind == FREYA_EXPR_INDEX &&
                step->left->type != NULL &&
                step->left->type->kind == FREYA_TYPE_STRING) {
                freya_checker_diag(checker, step->span,
                     "cannot assign to a string element; strings are "
                     "immutable");
            }
            step = step->left;
        }
        return type;
    }
}

/* Returns 1 when the block definitely returns on every path. */
static int check_stmt(FreyaChecker *checker, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_LET:
    case FREYA_STMT_VAR: {
        FreyaType *actual;
        if (stmt->bindings.count > 0) {
            FreyaType *expected = NULL;
            int all_named = 1;
            for (i = 0; i < stmt->bindings.count; i++) {
                FreyaBinding *binding =
                    (FreyaBinding *)freya_vec_get(&stmt->bindings, i);
                if (binding->name == NULL) {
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
            actual = freya_checker_check_expr(checker, stmt->expr, expected);
            if (actual->kind != FREYA_TYPE_TUPLE &&
                actual->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->expr->span,
                    "destructuring requires a tuple value, found %s",
                    freya_type_name(actual, name_buffer,
                                    sizeof name_buffer));
            } else if (actual->kind == FREYA_TYPE_TUPLE &&
                       actual->params.count != stmt->bindings.count) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->span,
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
                if (actual->kind == FREYA_TYPE_TUPLE &&
                    i < actual->params.count) {
                    freya_checker_expect_type(
                        checker, binding->span, binding->type,
                        *(FreyaType **)freya_vec_get(&actual->params, i),
                        "destructured element type mismatch");
                }
                freya_checker_declare_symbol_flag(
                    checker, binding->name, binding->type,
                    stmt->kind == FREYA_STMT_VAR, binding->span,
                    &binding->is_captured);
            }
            return 0;
        }
        int recursive = stmt->kind == FREYA_STMT_VAR &&
                        stmt->expr->kind == FREYA_EXPR_LAMBDA;
        freya_checker_validate_type(checker, stmt->declared, 0, "a variable");
        if (recursive) {
            freya_checker_declare_symbol_flag(
                checker, stmt->name, stmt->declared, 1, stmt->span,
                &stmt->is_captured);
        }
        actual = freya_checker_check_expr(checker, stmt->expr, stmt->declared);
        freya_checker_expect_type(checker, stmt->expr->span, stmt->declared, actual,
                    "initializer type mismatch");
        if (!recursive) {
            freya_checker_declare_symbol_flag(
                checker, stmt->name, stmt->declared,
                stmt->kind == FREYA_STMT_VAR, stmt->span, &stmt->is_captured);
        }
        return 0;
    }
    case FREYA_STMT_ASSIGN: {
        FreyaType *target_type = NULL;
        FreyaType *actual;
        int target_checked = 0;
        if (stmt->target->kind == FREYA_EXPR_FIELD &&
            stmt->target->text != NULL) {
            /* Field and property assignment share one receiver
               check. A property assignment desugars to the setter
               method call; compound assignment to a property is
               rejected explicitly rather than read-modify-write
               through getter and setter. */
            FreyaType *base = freya_checker_check_expr(
                checker, stmt->target->left, NULL);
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
                    FreyaExpr *root = stmt->target;
                    if (decl->is_class &&
                        !freya_checker_member_accessible(
                            checker, decl->name, field->is_pub)) {
                        freya_checker_diag_private_member(
                            checker, stmt->target->span, "field",
                            decl->name, field->name);
                    }
                    while (root->kind == FREYA_EXPR_FIELD ||
                           root->kind == FREYA_EXPR_INDEX) {
                        root = root->left;
                    }
                    if (root->kind != FREYA_EXPR_NAME) {
                        freya_checker_diag(
                            checker, stmt->target->span,
                            "the left side of an assignment must "
                            "start from a variable");
                    } else {
                        const FreyaCheckerSymbol *symbol =
                            freya_checker_lookup_symbol(checker,
                                                        root->text);
                        if (symbol != NULL && !symbol->mutable) {
                            freya_checker_diag(
                                checker, stmt->target->span,
                                "cannot assign to '%s' because it "
                                "is immutable; declare it with var "
                                "to allow assignment",
                                root->text);
                        }
                    }
                    target_type = field->type;
                    if (decl->type_params.count > 0 &&
                        base->type_args.count ==
                            decl->type_params.count) {
                        target_type = freya_checker_substitute_type(
                            checker, target_type, &decl->type_params,
                            &base->type_args);
                    }
                    stmt->target->type = target_type;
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
                            if (stmt->is_compound) {
                                freya_checker_diag(
                                    checker, stmt->span,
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
                                    &call->dyn_vtable,
                                    sizeof(FreyaDynVtableEntry));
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
            target_type = check_target(checker, stmt->target);
        }
        if (stmt->is_compound) {
            /* ++/-- on a float target steps by 1.0. */
            if ((stmt->op == FREYA_OP_ADD || stmt->op == FREYA_OP_SUB) &&
                stmt->expr->kind == FREYA_EXPR_INT &&
                stmt->expr->int_value == 1 &&
                freya_kind_is_numeric(target_type->kind) &&
                target_type->kind != FREYA_TYPE_INT) {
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
                if ((target_type->kind == FREYA_TYPE_STRUCT ||
                     target_type->kind == FREYA_TYPE_ENUM ||
                     target_type->kind == FREYA_TYPE_PARAM) &&
                    freya_type_equal(target_type, actual) &&
                    freya_checker_operator_trait(stmt->op, &trait_name,
                                                 &method_name) &&
                    freya_checker_find_trait_method_in(
                        checker, target_type, trait_name, method_name,
                        &tmatch)) {
                    stmt->trait_name = trait_name;
                    if (tmatch.impl != NULL) {
                        char receiver_name[512];
                        char buffer[768];
                        freya_type_mangled_name(tmatch.impl->receiver,
                                                receiver_name,
                                                sizeof receiver_name);
                        snprintf(buffer, sizeof buffer, "%s.%s.%s",
                                 receiver_name, trait_name,
                                 method_name);
                        stmt->resolved_name = freya_arena_strdup(
                            checker->arena, buffer);
                        stmt->type_args.count = 0;
                        if (tmatch.impl->type_params.count > 0) {
                            size_t k;
                            for (k = 0;
                                 k < target_type->type_args.count; k++) {
                                FREYA_VEC_PUSH(
                                    checker->arena, &stmt->type_args,
                                    FreyaType *,
                                    *(FreyaType **)freya_vec_get(
                                        &target_type->type_args, k));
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
        } else {
            actual = freya_checker_check_expr(checker, stmt->expr, target_type);
            freya_checker_expect_type(checker, stmt->expr->span, target_type, actual,
                        "assignment type mismatch");
        }
        return 0;
    }
    case FREYA_STMT_MATCH: {
        FreyaType *scrutinee = freya_checker_check_expr(checker, stmt->expr, NULL);
        int all_return = 0;
        freya_checker_check_match_arms(checker, scrutinee, &stmt->arms, NULL, 0,
                         stmt->span, &all_return);
        return all_return;
    }
    case FREYA_STMT_EXPR:
        freya_checker_check_expr(checker, stmt->expr, NULL);
        /* std.exit diverges: the path never falls through. */
        return stmt->expr->kind == FREYA_EXPR_CALL &&
               stmt->expr->std_id == FREYA_STD_EXIT;
    case FREYA_STMT_IF: {
        int all_return = 1;
        int has_else = 0;
        for (i = 0; i < stmt->branches.count; i++) {
            FreyaBranch *branch =
                (FreyaBranch *)freya_vec_get(&stmt->branches, i);
            size_t mark;
            int branch_returns;
            if (branch->condition != NULL) {
                FreyaType *condition =
                    freya_checker_check_expr(checker, branch->condition, NULL);
                if (condition->kind != FREYA_TYPE_BOOL &&
                    condition->kind != FREYA_TYPE_ERROR) {
                    freya_checker_diag(checker, branch->condition->span,
                         "if condition must be bool");
                }
            } else {
                has_else = 1;
            }
            mark = freya_checker_scope_enter(checker);
            branch_returns = freya_checker_check_block(checker, &branch->body);
            freya_checker_scope_leave(checker, mark);
            if (!branch_returns) {
                all_return = 0;
            }
        }
        return has_else && all_return;
    }
    case FREYA_STMT_WHILE: {
        FreyaType *condition = freya_checker_check_expr(checker, stmt->expr, NULL);
        size_t mark;
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(checker, stmt->expr->span,
                 "while condition must be bool");
        }
        mark = freya_checker_scope_enter(checker);
        checker->loop_depth++;
        freya_checker_check_block(checker, &stmt->body);
        checker->loop_depth--;
        freya_checker_scope_leave(checker, mark);
        return 0;
    }
    case FREYA_STMT_FOR: {
        FreyaType *iterable;
        FreyaType *elem = NULL;
        size_t mark;
        freya_checker_validate_type(checker, stmt->declared, 0, "a loop variable");
        iterable = freya_checker_check_expr(checker, stmt->expr, NULL);
        stmt->iterable_kind = FREYA_ITERABLE_NONE;
        if (iterable->kind == FREYA_TYPE_ARRAY) {
            stmt->iterable_kind = FREYA_ITERABLE_ARRAY;
            elem = iterable->elem;
        } else if (iterable->kind == FREYA_TYPE_STRING) {
            stmt->iterable_kind = FREYA_ITERABLE_STRING;
            elem = freya_checker_make_type(checker, FREYA_TYPE_CHAR, stmt->span);
        } else if (iterable->kind == FREYA_TYPE_MAP &&
                   iterable->type_args.count == 2) {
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
                   iterable->type_args.count == 1) {
            stmt->iterable_kind = FREYA_ITERABLE_ARRAY;
            elem = *(FreyaType **)freya_vec_get(&iterable->type_args,
                                                0);
        } else if (iterable->kind == FREYA_TYPE_RANGE) {
            stmt->iterable_kind = FREYA_ITERABLE_RANGE;
            elem = freya_checker_make_type(checker, FREYA_TYPE_INT, stmt->span);
        } else if (iterable->kind == FREYA_TYPE_ITERATOR) {
            stmt->iterable_kind = FREYA_ITERABLE_ADAPTER;
            elem = iterable->elem;
        } else if (iterable->kind == FREYA_TYPE_DYN &&
                   freya_checker_dyn_iterator_elem(
                       checker, iterable, &elem, &stmt->dyn_slot)) {
            stmt->iterable_kind = FREYA_ITERABLE_DYN;
            if (stmt->expr->kind == FREYA_EXPR_NAME) {
                const FreyaCheckerSymbol *symbol =
                    freya_checker_lookup_symbol(checker,
                                                stmt->expr->text);
                if (symbol != NULL && !symbol->mutable) {
                    freya_checker_diag(
                        checker, stmt->expr->span,
                        "iterator '%s' is immutable but its next "
                        "method takes var self; declare it with var",
                        stmt->expr->text);
                }
            }
        } else if (iterable->kind == FREYA_TYPE_STRUCT ||
                   iterable->kind == FREYA_TYPE_ENUM ||
                   iterable->kind == FREYA_TYPE_PARAM) {
            FreyaTraitMethodMatch tmatch;
            if (!freya_checker_find_trait_method_in(
                    checker, iterable, "Iterator", "next", &tmatch)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, stmt->expr->span,
                    "type %s is not iterable: it has no impl of "
                    "trait Iterator<Item>%s",
                    freya_type_name(iterable, name_buffer,
                                    sizeof name_buffer),
                    iterable->kind == FREYA_TYPE_PARAM
                        ? "; add an Iterator<Item> bound"
                        : "");
            } else {
                stmt->iterable_kind = FREYA_ITERABLE_USER;
                stmt->trait_name = "Iterator";
                if (tmatch.trait_args.count == 1) {
                    elem = *(FreyaType **)freya_vec_get(
                        &tmatch.trait_args, 0);
                }
                if (tmatch.impl != NULL) {
                    char receiver_name[512];
                    char buffer[768];
                    freya_type_mangled_name(tmatch.impl->receiver,
                                            receiver_name,
                                            sizeof receiver_name);
                    snprintf(buffer, sizeof buffer,
                             "%s.Iterator.next", receiver_name);
                    stmt->resolved_name =
                        freya_arena_strdup(checker->arena, buffer);
                    stmt->type_args.count = 0;
                    if (tmatch.impl->type_params.count > 0) {
                        size_t k;
                        for (k = 0; k < iterable->type_args.count; k++) {
                            FREYA_VEC_PUSH(
                                checker->arena, &stmt->type_args,
                                FreyaType *,
                                *(FreyaType **)freya_vec_get(
                                    &iterable->type_args, k));
                        }
                        freya_checker_check_bounds(
                            checker, &tmatch.impl->type_params,
                            &stmt->type_args, stmt->expr->span,
                            receiver_name);
                    }
                }
                /* next takes var self: a named iterator must be
                   mutable so it advances in place; a temporary is
                   owned by the loop. */
                if (stmt->expr->kind == FREYA_EXPR_NAME) {
                    const FreyaCheckerSymbol *symbol =
                        freya_checker_lookup_symbol(checker,
                                                    stmt->expr->text);
                    if (symbol != NULL && !symbol->mutable) {
                        freya_checker_diag(
                            checker, stmt->expr->span,
                            "iterator '%s' is immutable but its next "
                            "method takes var self; declare it with var",
                            stmt->expr->text);
                    }
                }
            }
        } else if (iterable->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            freya_checker_diag(checker, stmt->expr->span,
                 "for loop requires an array, string, range, "
                 "Iterator<T>, or iterator value, found %s",
                 freya_type_name(iterable, name_buffer,
                                 sizeof name_buffer));
        }
        if (elem != NULL) {
            freya_checker_expect_type(checker, stmt->declared->span, elem,
                        stmt->declared, "loop variable type mismatch");
        }
        mark = freya_checker_scope_enter(checker);
        freya_checker_declare_symbol(checker, stmt->name, stmt->declared, 0, stmt->span);
        checker->loop_depth++;
        freya_checker_check_block(checker, &stmt->body);
        checker->loop_depth--;
        freya_checker_scope_leave(checker, mark);
        return 0;
    }
    case FREYA_STMT_BREAK:
        if (checker->loop_depth == 0) {
            freya_checker_diag(checker, stmt->span, "break outside a loop");
        }
        return 0;
    case FREYA_STMT_CONTINUE:
        if (checker->loop_depth == 0) {
            freya_checker_diag(checker, stmt->span, "continue outside a loop");
        }
        return 0;
    case FREYA_STMT_MACRO_CALL:
        freya_checker_diag(checker, stmt->span,
                           "macro invocation was not expanded");
        return 0;
    case FREYA_STMT_YIELD:
        if (checker->yield_type == NULL) {
            freya_checker_diag(
                checker, stmt->span,
                "yield outside a generator function or generator "
                "lambda; declare it with 'generator function' (or "
                "'generator fn') returning Iterator<T>");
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
                checker, stmt->span,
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
                    checker, stmt->span,
                    "a generator cannot return a value; use 'yield "
                    "value' to produce elements and bare 'return' to "
                    "end iteration");
                freya_checker_check_expr(checker, stmt->expr, NULL);
            }
            return 1;
        }
        if (checker->return_type->kind == FREYA_TYPE_VOID) {
            if (stmt->expr != NULL) {
                freya_checker_diag(checker, stmt->span,
                     "function '%s' returns void and cannot return a value",
                     checker->function_name);
                freya_checker_check_expr(checker, stmt->expr, NULL);
            }
        } else {
            if (stmt->expr == NULL) {
                char name_buffer[160];
                freya_checker_diag(checker, stmt->span,
                     "function '%s' must return a value of type %s",
                     checker->function_name,
                     freya_type_name(checker->return_type, name_buffer,
                                     sizeof name_buffer));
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
    for (i = 0; i < body->count; i++) {
        FreyaStmt *stmt = *(FreyaStmt **)freya_vec_get(body, i);
        if (check_stmt(checker, stmt)) {
            definitely_returns = 1;
        }
    }
    return definitely_returns;
}

static int struct_cycle(FreyaChecker *checker, const FreyaStructDecl *decl,
                        FreyaVec *stack);

/* By-value containment through struct fields and tuple elements.
   Arrays, enums (heap payload), and function values break the
   chain: their storage is not inline. */
static int type_contains_struct(FreyaChecker *checker, const FreyaType *type,
                                FreyaVec *stack) {
    size_t i;
    if (type == NULL) {
        return 0;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            if (type_contains_struct(
                    checker,
                    *(FreyaType *const *)freya_vec_get(&type->params, i),
                    stack)) {
                return 1;
            }
        }
        return 0;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *inner =
            freya_checker_find_struct(checker, type->struct_name);
        return inner != NULL && struct_cycle(checker, inner, stack);
    }
    return 0;
}

/* Detects struct types that contain themselves by value. */
static int struct_cycle(FreyaChecker *checker, const FreyaStructDecl *decl,
                        FreyaVec *stack) {
    size_t i;
    for (i = 0; i < stack->count; i++) {
        if (*(const FreyaStructDecl **)freya_vec_get(stack, i) == decl) {
            return 1;
        }
    }
    FREYA_VEC_PUSH(checker->arena, stack, const FreyaStructDecl *, decl);
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        if (type_contains_struct(checker, field->type, stack)) {
            stack->count--;
            return 1;
        }
    }
    stack->count--;
    return 0;
}

static void validate_type_params(FreyaChecker *checker, const FreyaVec *params,
                                 const char *owner) {
    size_t i;
    size_t j;
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (param->span.length == 0) {
            /* Synthetic builtin declaration (Option, Pair, builtin
               traits): its parameter names never shadow user code. */
            continue;
        }
        if (freya_checker_is_builtin_name(param->name) ||
            strcmp(param->name, "void") == 0 ||
            strcmp(param->name, "bool") == 0 ||
            strcmp(param->name, "string") == 0 ||
            strcmp(param->name, "char") == 0) {
            freya_checker_diag(checker, param->span,
                 "type parameter '%s' in %s shadows a builtin type",
                 param->name, owner);
        }
        if (freya_checker_find_struct(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span,
                 "type parameter '%s' in %s shadows a struct type",
                 param->name, owner);
        }
        if (freya_checker_find_enum(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span,
                 "type parameter '%s' in %s shadows an enum type",
                 param->name, owner);
        }
        if (freya_checker_find_trait(checker, param->name) != NULL) {
            freya_checker_diag(checker, param->span,
                 "type parameter '%s' in %s shadows a trait",
                 param->name, owner);
        }
        for (j = 0; j < i; j++) {
            const FreyaTypeParam *other =
                (const FreyaTypeParam *)freya_vec_get(params, j);
            if (strcmp(param->name, other->name) == 0) {
                freya_checker_diag(checker, param->span,
                     "type parameter '%s' is declared twice in %s",
                     param->name, owner);
            }
        }
    }
}


/* C ABI mapping for extern signatures. Scalars map to the C
   types of the same width (int is int64_t, float is double,
   bool is _Bool, char is uint32_t), string is a borrowed
   NUL-terminated const char*, ptr is void*, and a callback fn
   type is a C function pointer whose parameters and result are
   integer-class, string, or ptr (floating-point callback
   arguments have no portable trampoline and are rejected). */

static const FreyaStructDecl *checker_struct_lookup(
    const void *context, const char *name) {
    return freya_checker_find_struct((const FreyaChecker *)context,
                                     name);
}

/* A repr(c) struct of at most 16 bytes passes by value. */
static int extern_struct_ok(FreyaChecker *checker,
                            const FreyaType *type) {
    const FreyaStructDecl *decl;
    size_t size;
    if (type->kind != FREYA_TYPE_STRUCT ||
        type->type_args.count > 0) {
        return 0;
    }
    decl = freya_checker_find_struct(checker, type->struct_name);
    if (decl == NULL || !decl->is_repr_c) {
        return 0;
    }
    size = freya_c_struct_layout(decl, checker_struct_lookup,
                                 checker, NULL, NULL, 0);
    return size > 0 && size <= 16;
}

int freya_checker_extern_type_ok(const FreyaType *type, int is_return) {
    size_t i;
    switch (type->kind) {
    case FREYA_TYPE_INT:
    case FREYA_TYPE_I32:
    case FREYA_TYPE_U32:
    case FREYA_TYPE_U64:
    case FREYA_TYPE_FLOAT:
    case FREYA_TYPE_F32:
    case FREYA_TYPE_BOOL:
    case FREYA_TYPE_CHAR:
    case FREYA_TYPE_STRING:
    case FREYA_TYPE_PTR:
        return 1;
    case FREYA_TYPE_VOID:
        return is_return;
    case FREYA_TYPE_FUNCTION:
        if (is_return || type->params.count > 6) {
            return 0;
        }
        for (i = 0; i < type->params.count; i++) {
            const FreyaType *param = *(FreyaType *const *)freya_vec_get(
                &type->params, i);
            if (!freya_checker_extern_type_ok(param, 0) ||
                param->kind == FREYA_TYPE_FUNCTION) {
                return 0;
            }
        }
        return freya_checker_extern_type_ok(type->return_type, 1) &&
               type->return_type->kind != FREYA_TYPE_FUNCTION;
    default:
        return 0;
    }
}

static void validate_function_signature(FreyaChecker *checker,
                                        FreyaFunction *function) {
    size_t j;
    validate_type_params(checker, &function->type_params, function->name);
    freya_checker_validate_bounds(checker, &function->type_params);
    if (function->name != NULL &&
        (freya_checker_is_builtin_name(function->name) ||
         strcmp(function->name, "Some") == 0 ||
         strcmp(function->name, "None") == 0 ||
         strcmp(function->name, "Ok") == 0 ||
         strcmp(function->name, "Err") == 0 ||
         strcmp(function->name, "Option") == 0 ||
         strcmp(function->name, "Map") == 0 ||
         strcmp(function->name, "Set") == 0 ||
         strcmp(function->name, "Result") == 0 ||
         strcmp(function->name, "Pair") == 0 ||
         strcmp(function->name, "JsonValue") == 0 ||
         strcmp(function->name, "Iterator") == 0 ||
         strcmp(function->name, "Future") == 0 ||
         strcmp(function->name, "Task") == 0 ||
         strcmp(function->name, "Channel") == 0 ||
         strcmp(function->name, "JoinHandle") == 0 ||
         freya_checker_is_builtin_trait_name(function->name))) {
        freya_checker_diag(checker, function->span,
             "'%s' is a builtin and cannot be redeclared",
             function->name);
    }
    freya_checker_validate_type(checker, function->return_type, 1, "a return type");
    if (function->is_generator &&
        function->return_type->kind != FREYA_TYPE_ITERATOR) {
        char name_buffer[160];
        freya_checker_diag(
            checker, function->span,
            "generator function '%s' must return Iterator<T>, found %s",
            function->name,
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_async &&
        function->return_type->kind != FREYA_TYPE_FUTURE) {
        char name_buffer[160];
        freya_checker_diag(
            checker, function->span,
            "async function '%s' must return Future<T>, found %s",
            function->name,
            freya_type_name(function->return_type, name_buffer,
                            sizeof name_buffer));
    }
    if (function->is_extern) {
        size_t e;
        if (function->type_params.count > 0) {
            freya_checker_diag(
                checker, function->span,
                "extern function '%s' cannot be generic; the C ABI "
                "has one concrete signature",
                function->name);
        }
        if (function->params.count > 12) {
            freya_checker_diag(
                checker, function->span,
                "extern function '%s' has %zu parameters; the FFI "
                "supports at most 12",
                function->name, function->params.count);
        }
        if (function->is_extern_variadic &&
            function->params.count == 0) {
            freya_checker_diag(
                checker, function->span,
                "variadic extern function '%s' needs at least "
                "one fixed parameter, as in C",
                function->name);
        }
        if (function->is_extern_variadic &&
            function->params.count > 6) {
            freya_checker_diag(
                checker, function->span,
                "variadic extern function '%s' has %zu fixed "
                "parameters; the FFI supports at most 6",
                function->name, function->params.count);
        }
        {
            size_t float_params = 0;
            size_t int_params = 0;
            for (e = 0; e < function->params.count; e++) {
                const FreyaParam *param =
                    (const FreyaParam *)freya_vec_get(
                        &function->params, e);
                if (param->type->kind == FREYA_TYPE_FLOAT ||
                    param->type->kind == FREYA_TYPE_F32) {
                    float_params++;
                } else {
                    int_params++;
                }
            }
            if (float_params > 8 || int_params > 12) {
                freya_checker_diag(
                    checker, function->span,
                    "extern function '%s' has %zu integer-class "
                    "and %zu float-class parameters; the FFI "
                    "supports at most 12 integer-class "
                    "and 8 float-class",
                    function->name, int_params, float_params);
            }
        }
        for (e = 0; e < function->params.count; e++) {
            const FreyaParam *param = (const FreyaParam *)freya_vec_get(
                &function->params, e);
            if (param->is_variadic || param->default_value != NULL ||
                param->is_var) {
                freya_checker_diag(
                    checker, param->span,
                    "extern parameter '%s' cannot be variadic, "
                    "defaulted, or var; write a trailing ... for "
                    "a variadic C function",
                    param->name);
            }
            if (!freya_checker_extern_type_ok(param->type, 0) &&
                !extern_struct_ok(checker, param->type)) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, param->span,
                    "extern parameter '%s' has type %s, which has "
                    "no C ABI mapping; use int, i32, u32, u64, "
                    "float, f32, bool, char, string, ptr, a "
                    "repr(c) struct of at most 16 bytes, or a "
                    "callback fn type",
                    param->name,
                    freya_type_name(param->type, name_buffer,
                                    sizeof name_buffer));
            }
        }
        if (!freya_checker_extern_type_ok(function->return_type, 1) &&
            !extern_struct_ok(checker, function->return_type)) {
            char name_buffer[160];
            freya_checker_diag(
                checker, function->span,
                "extern function '%s' returns %s, which has no C "
                "ABI mapping; use void, int, i32, u32, u64, float, "
                "f32, bool, char, string, ptr, or a repr(c) "
                "struct of at most 16 bytes",
                function->name,
                freya_type_name(function->return_type, name_buffer,
                                sizeof name_buffer));
        }
        if (function->extern_library == NULL ||
            function->extern_library[0] == '\0' ||
            function->extern_symbol == NULL ||
            function->extern_symbol[0] == '\0') {
            freya_checker_diag(
                checker, function->span,
                "extern function '%s' needs a non-empty library "
                "and symbol",
                function->name);
        }
    }
    {
        int seen_default = 0;
        for (j = 0; j < function->params.count; j++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, j);
            if (param->is_variadic &&
                j + 1 != function->params.count) {
                freya_checker_diag(
                    checker, param->span,
                    "variadic parameter '%s' must be the last "
                    "parameter of '%s'",
                    param->name, function->name);
            }
            if (param->is_variadic && param->default_value != NULL) {
                freya_checker_diag(
                    checker, param->span,
                    "variadic parameter '%s' cannot have a default "
                    "value",
                    param->name);
            }
            if (param->default_value != NULL) {
                seen_default = 1;
            } else if (!param->is_variadic && seen_default) {
                freya_checker_diag(
                    checker, param->span,
                    "parameter '%s' without a default follows a "
                    "parameter with a default in '%s'; parameters "
                    "with defaults must come last",
                    param->name, function->name);
            }
        }
    }
    for (j = 0; j < function->params.count; j++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, j);
        size_t k;
        freya_checker_validate_type(checker, param->type, 0, "a parameter");
        if (param->default_value != NULL) {
            FreyaExpr *value = param->default_value;
            FreyaTypeKind literal_kind = FREYA_TYPE_ERROR;
            if (value->kind == FREYA_EXPR_INT) {
                literal_kind = value->literal_kind;
            } else if (value->kind == FREYA_EXPR_FLOAT) {
                literal_kind = value->literal_kind;
            } else if (value->kind == FREYA_EXPR_BOOL) {
                literal_kind = FREYA_TYPE_BOOL;
            } else if (value->kind == FREYA_EXPR_STRING) {
                literal_kind = FREYA_TYPE_STRING;
            } else if (value->kind == FREYA_EXPR_UNARY &&
                       value->op == FREYA_OP_NEG &&
                       value->left->kind == FREYA_EXPR_INT) {
                literal_kind = FREYA_TYPE_INT;
            } else if (value->kind == FREYA_EXPR_UNARY &&
                       value->op == FREYA_OP_NEG &&
                       value->left->kind == FREYA_EXPR_FLOAT) {
                literal_kind = FREYA_TYPE_FLOAT;
            }
            if (literal_kind == FREYA_TYPE_ERROR) {
                freya_checker_diag(
                    checker, value->span,
                    "default value for parameter '%s' must be a "
                    "literal (numeric, bool, or string)",
                    param->name);
            } else if (param->type->kind != literal_kind) {
                char name_buffer[160];
                freya_checker_diag(
                    checker, value->span,
                    "default value for parameter '%s' has the wrong "
                    "type: parameter is %s",
                    param->name,
                    freya_type_name(param->type, name_buffer,
                                    sizeof name_buffer));
            }
        }
        for (k = 0; k < j; k++) {
            FreyaParam *other =
                (FreyaParam *)freya_vec_get(&function->params, k);
            if (strcmp(param->name, other->name) == 0) {
                freya_checker_diag(checker, param->span,
                     "parameter '%s' is declared twice", param->name);
            }
        }
    }
}

static void check_function_body(FreyaChecker *checker,
                                FreyaFunction *function) {
    size_t j;
    size_t mark;
    int definitely_returns;
    /* Inside an async body, return produces the Future element;
       the declared Future<T> is the call-site type. */
    checker->return_type =
        function->is_async &&
                function->return_type->kind == FREYA_TYPE_FUTURE
            ? function->return_type->elem
            : function->return_type;
    checker->yield_type =
        function->is_generator &&
                function->return_type->kind == FREYA_TYPE_ITERATOR
            ? function->return_type->elem
            : NULL;
    checker->in_async = function->is_async;
    checker->in_unsafe = 0;
    checker->function_name = function->name;
    checker->type_params = &function->type_params;
    checker->diags->current_file = function->file;
    checker->symbols.count = 0;
    checker->scope_depth = 0;
    checker->loop_depth = 0;
    for (j = 0; j < function->params.count; j++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, j);
        FreyaType *local_type = param->type;
        if (param->is_variadic) {
            /* Inside the body the variadic parameter is the
               collected array. */
            local_type = freya_checker_make_type(checker, FREYA_TYPE_ARRAY,
                                                 param->span);
            local_type->elem = param->type;
        }
        freya_checker_declare_symbol_flag(checker, param->name, local_type,
                                          param->is_var, param->span,
                                          &param->is_captured);
    }
    mark = freya_checker_scope_enter(checker);
    if (function->is_constructor && function->body.count > 0) {
        /* Written body first with returns rejected, then the
           synthesized return self with the flag cleared. */
        FreyaVec written = function->body;
        FreyaVec epilogue;
        written.count = function->body.count - 1;
        freya_vec_init(&epilogue, sizeof(FreyaStmt *));
        FREYA_VEC_PUSH(checker->arena, &epilogue, FreyaStmt *,
                       *(FreyaStmt **)freya_vec_get(
                           &function->body, function->body.count - 1));
        checker->current_is_constructor = 1;
        freya_checker_check_block(checker, &written);
        checker->current_is_constructor = 0;
        definitely_returns =
            freya_checker_check_block(checker, &epilogue);
    } else {
        checker->current_is_constructor = function->is_constructor;
        definitely_returns =
            freya_checker_check_block(checker, &function->body);
        checker->current_is_constructor = 0;
    }
    freya_checker_scope_leave(checker, mark);
    if (!function->is_generator &&
        checker->return_type->kind != FREYA_TYPE_VOID &&
        !definitely_returns) {
        char name_buffer[160];
        freya_checker_diag(checker, function->span,
             "function '%s' may finish without returning %s",
             function->name,
             freya_type_name(checker->return_type, name_buffer,
                             sizeof name_buffer));
    }
}

static int test_block_included(const FreyaChecker *checker,
                               const FreyaFunction *function) {
    if (!function->is_test && !function->is_setup &&
        !function->is_teardown) {
        return 1;
    }
    if (!checker->options.include_tests) {
        return 0;
    }
    return !checker->options.entry_tests_only ||
           function->in_entry_module;
}

int freya_check_with_options(FreyaArena *arena, FreyaProgram *program,
                             FreyaDiagList *diags,
                             FreyaCheckOptions options) {
    FreyaChecker checker;
    size_t i;
    size_t j;
    const FreyaFunction *main_function;
    checker.arena = arena;
    checker.program = program;
    checker.diags = diags;
    checker.scope_depth = 0;
    checker.loop_depth = 0;
    checker.return_type = NULL;
    checker.yield_type = NULL;
    checker.function_name = NULL;
    checker.type_params = NULL;
    checker.extra_type_params = NULL;
    checker.current_class_name = NULL;
    checker.current_is_constructor = 0;
    checker.options = options;
    freya_vec_init(&checker.symbols, sizeof(FreyaCheckerSymbol));
    freya_vec_init(&checker.lambdas, sizeof(FreyaExpr *));
    freya_vec_init(&checker.alias_stack, sizeof(const char *));

    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        for (j = 0; j < i; j++) {
            FreyaStructDecl *other =
                (FreyaStructDecl *)freya_vec_get(&program->structs, j);
            if (decl->name != NULL && other->name != NULL &&
                strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span, "struct '%s' is already declared",
                     decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Map") == 0 ||
             strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             strcmp(decl->name, "Iterator") == 0 ||
             strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Ok") == 0 ||
             strcmp(decl->name, "Err") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(&checker, decl->name) != NULL ||
             freya_checker_find_enum(&checker, decl->name) != NULL)) {
            freya_checker_diag(&checker, decl->span,
                 "struct name '%s' collides with an enum, trait, or "
                 "builtin type",
                 decl->name);
        }
        if (decl->fields.count == 0 && !decl->is_class) {
            freya_checker_diag(&checker, decl->span,
                 "struct '%s' must declare at least one field", decl->name);
        }
        for (j = 0; j < decl->fields.count; j++) {
            FreyaStructField *field =
                (FreyaStructField *)freya_vec_get(&decl->fields, j);
            size_t k;
            freya_checker_validate_type(&checker, field->type, 0, "a struct field");
            for (k = 0; k < j; k++) {
                FreyaStructField *other =
                    (FreyaStructField *)freya_vec_get(&decl->fields, k);
                if (strcmp(field->name, other->name) == 0) {
                    freya_checker_diag(&checker, field->span,
                         "field '%s' is declared twice in struct '%s'",
                         field->name, decl->name);
                }
            }
        }
        if (decl->is_class) {
            /* Property names share the member namespace with
               fields, and a getter/setter pair must agree on the
               property type. */
            size_t a;
            for (a = 0; a < program->impls.count; a++) {
                const FreyaImplDecl *impl =
                    (const FreyaImplDecl *)freya_vec_get(
                        &program->impls, a);
                size_t b;
                if (!impl->is_class_body ||
                    impl->receiver->struct_name == NULL ||
                    strcmp(impl->receiver->struct_name, decl->name) !=
                        0) {
                    continue;
                }
                for (b = 0; b < impl->methods.count; b++) {
                    const FreyaFunction *method =
                        (const FreyaFunction *)freya_vec_get(
                            &impl->methods, b);
                    const char *prop;
                    size_t f;
                    if (!method->is_property) {
                        continue;
                    }
                    prop = method->is_property_setter
                               ? method->name + 5
                               : method->name;
                    for (f = 0; f < decl->fields.count; f++) {
                        const FreyaStructField *field =
                            (const FreyaStructField *)freya_vec_get(
                                &decl->fields, f);
                        if (strcmp(field->name, prop) == 0) {
                            freya_checker_diag(
                                &checker, method->span,
                                "property '%s' collides with the "
                                "field of the same name in class "
                                "'%s'",
                                prop, decl->name);
                        }
                    }
                    if (method->is_property_setter &&
                        method->params.count == 2) {
                        size_t g;
                        for (g = 0; g < impl->methods.count; g++) {
                            const FreyaFunction *getter =
                                (const FreyaFunction *)freya_vec_get(
                                    &impl->methods, g);
                            if (getter->is_property &&
                                !getter->is_property_setter &&
                                strcmp(getter->name, prop) == 0) {
                                const FreyaParam *value =
                                    (const FreyaParam *)freya_vec_get(
                                        &method->params, 1);
                                if (!freya_type_equal(
                                        getter->return_type,
                                        value->type)) {
                                    char expected[160];
                                    char actual[160];
                                    freya_checker_diag(
                                        &checker, value->span,
                                        "property '%s' setter value "
                                        "type %s does not match the "
                                        "getter type %s",
                                        prop,
                                        freya_type_name(
                                            value->type, actual,
                                            sizeof actual),
                                        freya_type_name(
                                            getter->return_type,
                                            expected,
                                            sizeof expected));
                                }
                            }
                        }
                    }
                }
            }
        }
        {
            FreyaVec stack;
            freya_vec_init(&stack, sizeof(const FreyaStructDecl *));
            if (struct_cycle(&checker, decl, &stack)) {
                freya_checker_diag(&checker, decl->span,
                     "struct '%s' contains itself by value", decl->name);
            }
        }
    }

    for (i = 0; i < program->enums.count; i++) {
        FreyaEnumDecl *decl =
            (FreyaEnumDecl *)freya_vec_get(&program->enums, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        for (j = 0; j < i; j++) {
            FreyaEnumDecl *other =
                (FreyaEnumDecl *)freya_vec_get(&program->enums, j);
            if (decl->name != NULL && other->name != NULL &&
                strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                     "enum '%s' is already declared", decl->name);
            }
        }
        if (!decl->is_builtin && decl->name != NULL &&
            (strcmp(decl->name, "Some") == 0 ||
             strcmp(decl->name, "None") == 0 ||
             strcmp(decl->name, "Ok") == 0 ||
             strcmp(decl->name, "Err") == 0 ||
             strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
             strcmp(decl->name, "Result") == 0 ||
             strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
             freya_checker_is_builtin_trait_name(decl->name) ||
             freya_checker_find_trait(&checker, decl->name) != NULL ||
             strcmp(decl->name, "Iterator") == 0)) {
            freya_checker_diag(&checker, decl->span,
                 "enum name '%s' is reserved for a builtin type, trait, "
                 "or variant",
                 decl->name);
        }
        if (decl->variants.count == 0) {
            freya_checker_diag(&checker, decl->span,
                 "enum '%s' must declare at least one variant",
                 decl->name);
        }
        for (j = 0; j < decl->variants.count; j++) {
            FreyaEnumVariant *variant =
                (FreyaEnumVariant *)freya_vec_get(&decl->variants, j);
            size_t k;
            if (variant->payload != NULL) {
                freya_checker_validate_type(&checker, variant->payload, 0,
                              "a variant payload");
            }
            for (k = 0; k < j; k++) {
                FreyaEnumVariant *other = (FreyaEnumVariant *)freya_vec_get(
                    &decl->variants, k);
                if (strcmp(variant->name, other->name) == 0) {
                    freya_checker_diag(&checker, variant->span,
                         "variant '%s' is declared twice in enum '%s'",
                         variant->name, decl->name);
                }
            }
        }
    }

    for (i = 0; i < program->aliases.count; i++) {
        FreyaAliasDecl *decl =
            (FreyaAliasDecl *)freya_vec_get(&program->aliases, i);
        diags->current_file = decl->file;
        checker.type_params = NULL;
        checker.extra_type_params = NULL;
        for (j = 0; j < i; j++) {
            FreyaAliasDecl *other =
                (FreyaAliasDecl *)freya_vec_get(&program->aliases, j);
            if (strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                     "type alias '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_struct(&checker, decl->name) != NULL ||
            freya_checker_find_enum(&checker, decl->name) != NULL ||
            freya_checker_find_trait(&checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(&checker, decl->span,
                 "type alias '%s' collides with a declared type", decl->name);
        }
        {
            FreyaType *probe = freya_checker_make_type(
                &checker, FREYA_TYPE_STRUCT, decl->span);
            probe->struct_name = decl->name;
            freya_checker_validate_type(&checker, probe, 0, "a type alias");
        }
    }
    for (i = 0; i < program->constants.count; i++) {
        FreyaConstDecl *decl =
            (FreyaConstDecl *)freya_vec_get(&program->constants, i);
        FreyaType *actual;
        diags->current_file = decl->file;
        checker.type_params = NULL;
        checker.extra_type_params = NULL;
        for (j = 0; j < i; j++) {
            FreyaConstDecl *other =
                (FreyaConstDecl *)freya_vec_get(&program->constants, j);
            if (strcmp(decl->name, other->name) == 0) {
                freya_checker_diag(&checker, decl->span,
                     "constant '%s' is already declared", decl->name);
            }
        }
        if (freya_checker_find_function(&checker, decl->name) != NULL ||
            freya_checker_is_builtin_name(decl->name)) {
            freya_checker_diag(&checker, decl->span,
                 "constant '%s' collides with a function or builtin",
                 decl->name);
        }
        freya_checker_validate_type(&checker, decl->type, 0, "a constant");
        if (!freya_kind_is_numeric(decl->type->kind) &&
            decl->type->kind != FREYA_TYPE_BOOL &&
            decl->type->kind != FREYA_TYPE_CHAR &&
            decl->type->kind != FREYA_TYPE_STRING) {
            freya_checker_diag(&checker, decl->span,
                 "constants must have a numeric, bool, char, or "
                 "string type");
        }
        if (!((decl->value->kind == FREYA_EXPR_INT ||
               decl->value->kind == FREYA_EXPR_FLOAT ||
               decl->value->kind == FREYA_EXPR_BOOL ||
               decl->value->kind == FREYA_EXPR_STRING) ||
              (decl->value->kind == FREYA_EXPR_UNARY &&
               decl->value->op == FREYA_OP_NEG &&
               (decl->value->left->kind == FREYA_EXPR_INT ||
                decl->value->left->kind == FREYA_EXPR_FLOAT)))) {
            freya_checker_diag(&checker, decl->value->span,
                 "constant value must be a literal");
        }
        checker.symbols.count = 0;
        checker.scope_depth = 0;
        checker.lambdas.count = 0;
        actual = freya_checker_check_expr(&checker, decl->value, decl->type);
        freya_checker_expect_type(&checker, decl->value->span, decl->type,
                                  actual, "constant type mismatch");
    }

    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        FreyaVec *context;
        diags->current_file = decl->file;
        context = freya_checker_trait_context(&checker, decl);
        checker.type_params = context;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &decl->type_params, decl->name);
        freya_checker_validate_bounds(&checker, &decl->type_params);
        if (!decl->is_builtin) {
            freya_checker_validate_supertraits(&checker, decl);
        }
        if (!decl->is_builtin) {
            for (j = 0; j < i; j++) {
                FreyaTraitDecl *other = (FreyaTraitDecl *)freya_vec_get(
                    &program->traits, j);
                if (!other->is_builtin && decl->name != NULL &&
                    other->name != NULL &&
                    strcmp(decl->name, other->name) == 0) {
                    freya_checker_diag(&checker, decl->span,
                         "trait '%s' is already declared", decl->name);
                }
            }
            if (decl->name != NULL &&
                (freya_checker_is_builtin_trait_name(decl->name) ||
                 strcmp(decl->name, "Option") == 0 ||
                 strcmp(decl->name, "Map") == 0 ||
                 strcmp(decl->name, "Set") == 0 ||
                 strcmp(decl->name, "Result") == 0 ||
                 strcmp(decl->name, "Pair") == 0 ||
             strcmp(decl->name, "JsonValue") == 0 ||
                 strcmp(decl->name, "Some") == 0 ||
                 strcmp(decl->name, "None") == 0 ||
                 strcmp(decl->name, "Ok") == 0 ||
                 strcmp(decl->name, "Err") == 0 ||
                 freya_checker_find_struct(&checker, decl->name) != NULL ||
                 freya_checker_find_enum(&checker, decl->name) != NULL ||
                 freya_checker_find_function(&checker, decl->name) !=
                     NULL)) {
                freya_checker_diag(&checker, decl->span,
                     "trait name '%s' collides with a builtin trait or "
                     "a declared type or function",
                     decl->name);
            }
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            size_t k;
            diags->current_file = method->file;
            checker.type_params = context;
            checker.extra_type_params = NULL;
            if (method->type_params.count > 0) {
                freya_checker_diag(&checker, method->span,
                     "trait method '%s' must not declare its own type "
                     "parameters",
                     method->name);
            }
            for (k = 0; k < j; k++) {
                FreyaFunction *other = (FreyaFunction *)freya_vec_get(
                    &decl->methods, k);
                if (strcmp(method->name, other->name) == 0) {
                    freya_checker_diag(&checker, method->span,
                         "method '%s' is declared twice in trait '%s'",
                         method->name, decl->name);
                }
            }
            freya_checker_validate_type(&checker, method->return_type, 1,
                                        "a return type");
            if (method->params.count == 0) {
                freya_checker_diag(&checker, method->span,
                     "trait method '%s' must take self as its first "
                     "parameter",
                     method->name);
            }
            for (k = 0; k < method->params.count; k++) {
                FreyaParam *param =
                    (FreyaParam *)freya_vec_get(&method->params, k);
                freya_checker_validate_type(&checker, param->type, 0,
                                            "a parameter");
                if (param->default_value != NULL || param->is_variadic) {
                    freya_checker_diag(&checker, param->span,
                         "trait method parameter '%s' cannot have a "
                         "default value or be variadic",
                         param->name);
                }
                if (k == 0 &&
                    (strcmp(param->name, "self") != 0 ||
                     param->type->kind != FREYA_TYPE_PARAM ||
                     param->type->struct_name == NULL ||
                     strcmp(param->type->struct_name, "Self") != 0)) {
                    freya_checker_diag(&checker, param->span,
                         "the first parameter of trait method '%s' "
                         "must be self: Self (or var self: Self)",
                         method->name);
                }
            }
        }
    }

    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        const FreyaTraitDecl *trait = NULL;
        diags->current_file = impl->file;
        checker.type_params = &impl->type_params;
        checker.extra_type_params = NULL;
        validate_type_params(&checker, &impl->type_params, "impl");
        freya_checker_validate_bounds(&checker, &impl->type_params);
        freya_checker_validate_type(&checker, impl->receiver, 0,
                                    "an impl receiver");
        if (impl->receiver->kind != FREYA_TYPE_STRUCT &&
            impl->receiver->kind != FREYA_TYPE_ENUM &&
            impl->receiver->kind != FREYA_TYPE_ERROR) {
            freya_checker_diag(&checker, impl->span,
                 "impl receiver must be a struct or enum type");
        }
        if (impl->type_params.count > 0 &&
            (impl->receiver->kind == FREYA_TYPE_STRUCT ||
             impl->receiver->kind == FREYA_TYPE_ENUM)) {
            size_t k;
            int in_order =
                impl->receiver->type_args.count ==
                impl->type_params.count;
            for (k = 0; in_order && k < impl->type_params.count; k++) {
                const FreyaTypeParam *param =
                    (const FreyaTypeParam *)freya_vec_get(
                        &impl->type_params, k);
                const FreyaType *arg = *(FreyaType *const *)freya_vec_get(
                    &impl->receiver->type_args, k);
                if (arg->kind != FREYA_TYPE_PARAM ||
                    arg->struct_name == NULL ||
                    strcmp(arg->struct_name, param->name) != 0) {
                    in_order = 0;
                }
            }
            if (!in_order) {
                freya_checker_diag(&checker, impl->span,
                     "generic impl receiver must apply the impl type "
                     "parameters in order, as in impl<T> Box<T>: or "
                     "impl<T> Show for Box<T>:");
            }
        }
        if (impl->trait_name != NULL) {
            size_t k;
            if (impl->trait_module_alias != NULL) {
                freya_checker_diag(&checker, impl->span,
                     "unknown module '%s'", impl->trait_module_alias);
            }
            trait = freya_checker_find_trait(&checker, impl->trait_name);
            if (strcmp(impl->trait_name, "Hash") == 0) {
                freya_checker_diag(
                    &checker, impl->span,
                    "Hash is a builtin marker bound and cannot be "
                    "implemented; hashable types are fixed");
            }
            if (trait == NULL) {
                freya_checker_diag(&checker, impl->span,
                     "unknown trait '%s' in impl", impl->trait_name);
            } else {
                if (impl->trait_args.count !=
                    trait->type_params.count) {
                    freya_checker_diag(&checker, impl->span,
                         "trait '%s' requires %zu type argument(s) in "
                         "an impl, found %zu",
                         trait->name, trait->type_params.count,
                         impl->trait_args.count);
                }
                for (k = 0; k < impl->trait_args.count; k++) {
                    freya_checker_validate_type(
                        &checker,
                        *(FreyaType **)freya_vec_get(&impl->trait_args,
                                                     k),
                        0, "a trait type argument");
                }
                freya_checker_check_bounds(&checker,
                                           &trait->type_params,
                                           &impl->trait_args, impl->span,
                                           trait->name);
                freya_checker_check_impl_supertraits(&checker, impl,
                                                     trait);
            }
            for (k = 0; k < i; k++) {
                FreyaImplDecl *other = (FreyaImplDecl *)freya_vec_get(
                    &program->impls, k);
                if (other->trait_name != NULL &&
                    strcmp(other->trait_name, impl->trait_name) == 0 &&
                    other->receiver->kind == impl->receiver->kind &&
                    other->receiver->struct_name != NULL &&
                    impl->receiver->struct_name != NULL &&
                    strcmp(other->receiver->struct_name,
                           impl->receiver->struct_name) == 0) {
                    char name_buffer[160];
                    freya_checker_diag(&checker, impl->span,
                         "duplicate impl of trait '%s' for type %s; a "
                         "type implements a trait at most once",
                         impl->trait_name,
                         freya_type_name(impl->receiver, name_buffer,
                                         sizeof name_buffer));
                }
            }
        } else if (impl->methods.count == 0) {
            freya_checker_diag(&checker, impl->span,
                 "impl block must declare at least one method");
        }
        for (j = 0; j < impl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl->methods, j);
            size_t a;
            size_t b;
            checker.type_params = &method->type_params;
            checker.extra_type_params = &impl->type_params;
            diags->current_file = method->file;
            validate_function_signature(&checker, method);
            if (method->is_static) {
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(
                        &checker, method->span,
                        "static method '%s' must not declare its own "
                        "type parameters; the class type parameters "
                        "are supplied as in Point<int>::%s(...)",
                        method->name, method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (strcmp(param->name, "self") == 0) {
                        freya_checker_diag(
                            &checker, param->span,
                            method->is_constructor
                                ? "a constructor must not declare a "
                                  "self parameter; self is the value "
                                  "being initialized"
                                : "static method '%s' must not declare "
                                  "a self parameter",
                            method->name);
                    }
                    if (method->is_constructor && param->is_variadic) {
                        const FreyaStructDecl *decl =
                            freya_checker_find_struct(
                                &checker, impl->receiver->struct_name);
                        size_t f;
                        if (decl != NULL) {
                            for (f = 0; f < decl->fields.count; f++) {
                                const FreyaStructField *field =
                                    (const FreyaStructField *)
                                        freya_vec_get(&decl->fields, f);
                                if (strcmp(field->name, param->name) ==
                                    0) {
                                    freya_checker_diag(
                                        &checker, param->span,
                                        "constructor parameter '%s' "
                                        "matches a field and cannot "
                                        "be variadic",
                                        param->name);
                                }
                            }
                        }
                    }
                }
            } else if (method->params.count == 0) {
                freya_checker_diag(&checker, method->span,
                     "method '%s' must take self as its first "
                     "parameter",
                     method->name);
            } else {
                FreyaParam *self_param =
                    (FreyaParam *)freya_vec_get(&method->params, 0);
                if (self_param->default_value != NULL ||
                    self_param->is_variadic) {
                    freya_checker_diag(
                        &checker, self_param->span,
                        "self cannot have a default value or be "
                        "variadic");
                }
                if (strcmp(self_param->name, "self") != 0) {
                    freya_checker_diag(&checker, self_param->span,
                         "the first parameter of method '%s' must be "
                         "named self",
                         method->name);
                }
                if (!freya_type_equal(self_param->type, impl->receiver)) {
                    char expected[160];
                    char actual[160];
                    freya_checker_diag(&checker, self_param->span,
                         "self type of method '%s' must be %s, found %s",
                         method->name,
                         freya_type_name(impl->receiver, expected,
                                         sizeof expected),
                         freya_type_name(self_param->type, actual,
                                         sizeof actual));
                }
            }
            if (method->is_property && !method->is_property_setter &&
                method->params.count != 1) {
                freya_checker_diag(
                    &checker, method->span,
                    "property '%s' getter takes only self",
                    method->name);
            }
            if (method->is_property_setter) {
                const char *prop = method->name + 5; /* $set$ */
                if (method->params.count != 2) {
                    freya_checker_diag(
                        &checker, method->span,
                        "property '%s' setter takes exactly one "
                        "value parameter",
                        prop);
                } else {
                    FreyaParam *value = (FreyaParam *)freya_vec_get(
                        &method->params, 1);
                    if (value->default_value != NULL ||
                        value->is_variadic || value->is_var) {
                        freya_checker_diag(
                            &checker, value->span,
                            "property '%s' setter value cannot be "
                            "var, variadic, or have a default",
                            prop);
                    }
                }
            }
            if (trait != NULL) {
                const FreyaFunction *trait_method = NULL;
                size_t k;
                if (method->type_params.count > 0) {
                    freya_checker_diag(&checker, method->span,
                         "trait impl method '%s' must not declare its "
                         "own type parameters",
                         method->name);
                }
                for (k = 0; k < method->params.count; k++) {
                    FreyaParam *param = (FreyaParam *)freya_vec_get(
                        &method->params, k);
                    if (param->default_value != NULL ||
                        param->is_variadic) {
                        freya_checker_diag(&checker, param->span,
                             "trait impl method parameter '%s' cannot "
                             "have a default value or be variadic",
                             param->name);
                    }
                }
                for (k = 0; k < trait->methods.count; k++) {
                    const FreyaFunction *candidate =
                        (const FreyaFunction *)freya_vec_get(
                            &trait->methods, k);
                    if (strcmp(candidate->name, method->name) == 0) {
                        trait_method = candidate;
                    }
                }
                if (trait_method == NULL) {
                    freya_checker_diag(&checker, method->span,
                         "method '%s' is not declared in trait '%s'",
                         method->name, trait->name);
                } else {
                    FreyaTraitMethodMatch match;
                    FreyaVec expected_params;
                    FreyaType *expected_return;
                    int matches = 1;
                    memset(&match, 0, sizeof match);
                    match.trait = trait;
                    match.impl = impl;
                    match.method = trait_method;
                    match.impl_method = method;
                    match.trait_args = impl->trait_args;
                    expected_params =
                        freya_checker_trait_signature_params(
                            &checker, &match, impl->receiver);
                    expected_return =
                        freya_checker_substitute_trait_type(
                            &checker, &match, impl->receiver,
                            trait_method->return_type);
                    if (expected_params.count != method->params.count ||
                        !freya_type_equal(expected_return,
                                          method->return_type)) {
                        matches = 0;
                    }
                    for (k = 0; matches &&
                                k < expected_params.count;
                         k++) {
                        const FreyaParam *expected =
                            (const FreyaParam *)freya_vec_get(
                                &expected_params, k);
                        const FreyaParam *actual =
                            (const FreyaParam *)freya_vec_get(
                                &method->params, k);
                        if (expected->is_var != actual->is_var ||
                            !freya_type_equal(expected->type,
                                              actual->type)) {
                            matches = 0;
                        }
                    }
                    if (!matches) {
                        freya_checker_diag(&checker, method->span,
                             "method '%s' does not match the signature "
                             "declared in trait '%s'",
                             method->name, trait->name);
                    }
                }
            }
            for (a = 0; a < program->impls.count; a++) {
                FreyaImplDecl *other_impl =
                    (FreyaImplDecl *)freya_vec_get(&program->impls, a);
                char left_name[512];
                char right_name[512];
                freya_type_mangled_name(impl->receiver, left_name,
                                        sizeof left_name);
                freya_type_mangled_name(other_impl->receiver, right_name,
                                        sizeof right_name);
                if (strcmp(left_name, right_name) != 0) {
                    continue;
                }
                for (b = 0; b < other_impl->methods.count; b++) {
                    FreyaFunction *other = (FreyaFunction *)freya_vec_get(
                        &other_impl->methods, b);
                    int same_category =
                        (impl->trait_name == NULL &&
                         other_impl->trait_name == NULL) ||
                        a == i;
                    if (other != method && same_category &&
                        strcmp(other->name, method->name) == 0 &&
                        (a < i || (a == i && b < j))) {
                        freya_checker_diag(&checker, method->span,
                             "method '%s' is already declared for "
                             "type %s",
                             method->name, left_name);
                    }
                }
            }
        }
        if (trait != NULL) {
            size_t k;
            for (k = 0; k < trait->methods.count; k++) {
                const FreyaFunction *trait_method =
                    (const FreyaFunction *)freya_vec_get(&trait->methods,
                                                         k);
                int provided = 0;
                if (trait_method->has_body) {
                    continue;
                }
                for (j = 0; j < impl->methods.count; j++) {
                    FreyaFunction *method = (FreyaFunction *)freya_vec_get(
                        &impl->methods, j);
                    if (strcmp(method->name, trait_method->name) == 0) {
                        provided = 1;
                    }
                }
                if (!provided) {
                    char name_buffer[160];
                    freya_checker_diag(&checker, impl->span,
                         "impl of trait '%s' for type %s is missing "
                         "method '%s'",
                         trait->name,
                         freya_type_name(impl->receiver, name_buffer,
                                         sizeof name_buffer),
                         trait_method->name);
                }
            }
        }
    }

    checker.extra_type_params = NULL;

    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        diags->current_file = function->file;
        checker.type_params = &function->type_params;
        checker.extra_type_params = NULL;
        if (!test_block_included(&checker, function)) {
            continue;
        }
        validate_function_signature(&checker, function);
        if (function->is_test &&
            (function->test_name == NULL ||
             function->test_name[0] == '\0' ||
             strchr(function->test_name, '\n') != NULL ||
             strchr(function->test_name, '\r') != NULL)) {
            freya_checker_diag(&checker, function->span,
                 "test name must be non-empty and contain no newline");
        }
        for (j = 0; j < i; j++) {
            FreyaFunction *other =
                (FreyaFunction *)freya_vec_get(&program->functions, j);
            int same_file =
                (function->file == NULL && other->file == NULL) ||
                (function->file != NULL && other->file != NULL &&
                 strcmp(function->file, other->file) == 0);
            if (!test_block_included(&checker, other)) {
                continue;
            }
            if (same_file && function->is_test && other->is_test &&
                function->test_name != NULL &&
                other->test_name != NULL &&
                strcmp(function->test_name, other->test_name) == 0) {
                freya_checker_diag(&checker, function->span,
                     "test '%s' is already declared in this file",
                     function->test_name);
            }
            if (same_file &&
                ((function->is_setup && other->is_setup) ||
                 (function->is_teardown && other->is_teardown))) {
                freya_checker_diag(&checker, function->span,
                     "only one %s block is allowed per file",
                     function->is_setup ? "setup" : "teardown");
            }
            if (function->name != NULL && other->name != NULL &&
                strcmp(function->name, other->name) == 0) {
                freya_checker_diag(&checker, function->span,
                     "function '%s' is already declared", function->name);
            }
        }
    }

    checker.type_params = NULL;
    main_function = freya_checker_find_function(&checker, "main");
    if (main_function == NULL && !options.require_main) {
        /* freya test: no main required, and none is run. */
    } else if (main_function == NULL) {
        freya_checker_diag(&checker, freya_span_make(0, 0, 1, 1),
             "program has no main function; declare "
             "function main() -> void: or function main() -> int:");
    } else {
        diags->current_file = main_function->file;
        if (main_function->type_params.count != 0) {
            freya_checker_diag(&checker, main_function->span,
                 "main must not be generic");
        }
        if (main_function->params.count != 0) {
            freya_checker_diag(&checker, main_function->span,
                 "main must take no parameters");
        }
        if (main_function->is_generator) {
            freya_checker_diag(&checker, main_function->span,
                 "main cannot be a generator function");
        }
        if (main_function->is_async) {
            freya_checker_diag(&checker, main_function->span,
                 "main cannot be an async function; run the future "
                 "explicitly with std.block_on");
        }
        if (main_function->is_extern || main_function->is_host) {
            freya_checker_diag(&checker, main_function->span,
                 "main cannot be an extern or host function");
        }
        if (main_function->return_type->kind != FREYA_TYPE_VOID &&
            main_function->return_type->kind != FREYA_TYPE_INT) {
            freya_checker_diag(&checker, main_function->span,
                 "main must return void or int");
        }
    }

    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        if (!test_block_included(&checker, function)) {
            continue;
        }
        checker.extra_type_params = NULL;
        checker.current_class_name = NULL;
        if (!function->is_extern && !function->is_host) {
            check_function_body(&checker, function);
        }
    }
    for (i = 0; i < program->impls.count; i++) {
        FreyaImplDecl *impl =
            (FreyaImplDecl *)freya_vec_get(&program->impls, i);
        for (j = 0; j < impl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl->methods, j);
            checker.extra_type_params = &impl->type_params;
            checker.current_class_name =
                impl->is_class_body ? impl->receiver->struct_name : NULL;
            check_function_body(&checker, method);
        }
    }
    checker.current_class_name = NULL;
    checker.extra_type_params = NULL;
    for (i = 0; i < program->traits.count; i++) {
        FreyaTraitDecl *decl =
            (FreyaTraitDecl *)freya_vec_get(&program->traits, i);
        if (decl->is_builtin) {
            continue;
        }
        for (j = 0; j < decl->methods.count; j++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&decl->methods, j);
            FreyaVec saved_params;
            if (!method->has_body) {
                continue;
            }
            /* Default bodies are checked once, abstractly, with
               Self bounded by the trait itself. */
            saved_params = method->type_params;
            method->type_params =
                *freya_checker_trait_context(&checker, decl);
            checker.extra_type_params = NULL;
            check_function_body(&checker, method);
            method->type_params = saved_params;
        }
    }
    checker.extra_type_params = NULL;

    checker.type_params = NULL;
    diags->current_file = NULL;
    return !freya_diag_has_errors(diags);
}

int freya_check(FreyaArena *arena, FreyaProgram *program,
                FreyaDiagList *diags) {
    FreyaCheckOptions options;
    options.include_tests = 0;
    options.entry_tests_only = 0;
    options.require_main = 1;
    return freya_check_with_options(arena, program, diags, options);
}
