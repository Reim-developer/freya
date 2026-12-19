#include "checker/checker.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const char *name;
    FreyaType *type;
    int mutable;
    int depth;
} Symbol;

typedef struct {
    FreyaArena *arena;
    FreyaProgram *program;
    FreyaDiagList *diags;
    FreyaVec symbols; /* Symbol */
    int scope_depth;
    int loop_depth;
    FreyaType *return_type;
    const char *function_name;
    const FreyaVec *type_params; /* FreyaTypeParam of current declaration */
} Checker;

static FreyaType *make_type(Checker *checker, FreyaTypeKind kind,
                            FreyaSpan span) {
    FreyaType *type =
        (FreyaType *)freya_arena_alloc(checker->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    return type;
}

static FreyaType *error_type(Checker *checker, FreyaSpan span) {
    return make_type(checker, FREYA_TYPE_ERROR, span);
}

static void diag(Checker *checker, FreyaSpan span, const char *format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    freya_diag_add(checker->arena, checker->diags, span, "%s", buffer);
}

static const FreyaFunction *find_function(const Checker *checker,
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

static const FreyaStructDecl *find_struct(const Checker *checker,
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

static int is_builtin_name(const char *name) {
    return strcmp(name, "print") == 0 || strcmp(name, "len") == 0 ||
           strcmp(name, "int") == 0 || strcmp(name, "float") == 0;
}

static int is_type_param(const Checker *checker, const char *name) {
    size_t i;
    if (checker->type_params == NULL || name == NULL) {
        return 0;
    }
    for (i = 0; i < checker->type_params->count; i++) {
        const FreyaTypeParam *param = (const FreyaTypeParam *)freya_vec_get(
            checker->type_params, i);
        if (strcmp(param->name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Clones a type replacing type parameters with type arguments. */
static FreyaType *substitute_type(Checker *checker, const FreyaType *type,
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
    result = make_type(checker, type->kind, type->span);
    result->struct_name = type->struct_name;
    result->module_alias = type->module_alias;
    if (type->elem != NULL) {
        result->elem = substitute_type(checker, type->elem, params, args);
    }
    for (i = 0; i < type->type_args.count; i++) {
        FreyaType *arg = substitute_type(
            checker, *(FreyaType **)freya_vec_get(&type->type_args, i),
            params, args);
        FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                       arg);
    }
    return result;
}

/* Validates that a type refers to declared structs and that void appears
   only where allow_void is set (function return types). */
static void validate_type(Checker *checker, FreyaType *type, int allow_void,
                          const char *context) {
    size_t i;
    if (type->kind == FREYA_TYPE_VOID && !allow_void) {
        diag(checker, type->span, "void is not a valid type for %s", context);
        return;
    }
    if (type->kind == FREYA_TYPE_PARAM) {
        if (!is_type_param(checker, type->struct_name)) {
            diag(checker, type->span, "unknown type '%s'",
                 type->struct_name == NULL ? "?" : type->struct_name);
        }
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaStructDecl *decl;
        if (type->module_alias != NULL) {
            diag(checker, type->span, "unknown module '%s'",
                 type->module_alias);
            return;
        }
        if (type->type_args.count == 0 &&
            is_type_param(checker, type->struct_name)) {
            type->kind = FREYA_TYPE_PARAM;
            return;
        }
        if (is_builtin_name(type->struct_name == NULL ? ""
                                                      : type->struct_name) ||
            (type->struct_name != NULL &&
             (strcmp(type->struct_name, "void") == 0 ||
              strcmp(type->struct_name, "bool") == 0 ||
              strcmp(type->struct_name, "string") == 0))) {
            diag(checker, type->span, "'%s' is not a generic type",
                 type->struct_name);
            return;
        }
        decl = find_struct(checker, type->struct_name);
        if (decl == NULL) {
            diag(checker, type->span, "unknown type '%s'",
                 type->struct_name == NULL ? "?" : type->struct_name);
            return;
        }
        if (decl->type_params.count == 0 && type->type_args.count > 0) {
            diag(checker, type->span, "struct '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            type->type_args.count != decl->type_params.count) {
            diag(checker, type->span,
                 "generic struct '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 type->type_args.count);
        }
        for (i = 0; i < type->type_args.count; i++) {
            validate_type(checker,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          0, "a type argument");
        }
        return;
    }
    if (type->kind == FREYA_TYPE_ARRAY) {
        validate_type(checker, type->elem, 0, context);
    }
}

static void expect_type(Checker *checker, FreyaSpan span,
                        const FreyaType *expected, const FreyaType *actual,
                        const char *context) {
    char expected_name[160];
    char actual_name[160];
    if (expected->kind == FREYA_TYPE_ERROR ||
        actual->kind == FREYA_TYPE_ERROR) {
        return;
    }
    if (!freya_type_equal(expected, actual)) {
        diag(checker, span, "%s: expected %s, found %s", context,
             freya_type_name(expected, expected_name, sizeof expected_name),
             freya_type_name(actual, actual_name, sizeof actual_name));
    }
}

static const Symbol *find_symbol(const Checker *checker, const char *name) {
    size_t i = checker->symbols.count;
    while (i > 0) {
        const Symbol *symbol;
        i--;
        symbol = (const Symbol *)freya_vec_get(&checker->symbols, i);
        if (strcmp(symbol->name, name) == 0) {
            return symbol;
        }
    }
    return NULL;
}

static void declare_symbol(Checker *checker, const char *name,
                           FreyaType *type, int mutable, FreyaSpan span) {
    size_t i;
    Symbol symbol;
    for (i = 0; i < checker->symbols.count; i++) {
        const Symbol *existing =
            (const Symbol *)freya_vec_get(&checker->symbols, i);
        if (existing->depth == checker->scope_depth &&
            strcmp(existing->name, name) == 0) {
            diag(checker, span, "'%s' is already declared in this scope",
                 name);
            return;
        }
    }
    symbol.name = name;
    symbol.type = type;
    symbol.mutable = mutable;
    symbol.depth = checker->scope_depth;
    FREYA_VEC_PUSH(checker->arena, &checker->symbols, Symbol, symbol);
}

static size_t scope_enter(Checker *checker) {
    checker->scope_depth++;
    return checker->symbols.count;
}

static void scope_leave(Checker *checker, size_t mark) {
    checker->symbols.count = mark;
    checker->scope_depth--;
}

static FreyaType *check_expr(Checker *checker, FreyaExpr *expr,
                             FreyaType *expected);

static FreyaType *check_call(Checker *checker, FreyaExpr *expr) {
    const char *name = expr->left->text;
    size_t i;
    if (expr->left->kind != FREYA_EXPR_NAME) {
        diag(checker, expr->span, "only a named function can be called");
        for (i = 0; i < expr->args.count; i++) {
            check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return error_type(checker, expr->span);
    }
    if (expr->module_alias != NULL) {
        diag(checker, expr->span, "unknown module '%s'",
             expr->module_alias);
        for (i = 0; i < expr->args.count; i++) {
            check_expr(checker,
                       *(FreyaExpr **)freya_vec_get(&expr->args, i), NULL);
        }
        return error_type(checker, expr->span);
    }
    if (is_builtin_name(name) && expr->type_args.count > 0) {
        diag(checker, expr->span, "builtin '%s' is not generic", name);
    }
    if (strcmp(name, "print") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            diag(checker, expr->span,
                 "print expects 1 argument, found %zu", expr->args.count);
            return make_type(checker, FREYA_TYPE_VOID, expr->span);
        }
        arg_type = check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (arg_type->kind != FREYA_TYPE_INT &&
            arg_type->kind != FREYA_TYPE_FLOAT &&
            arg_type->kind != FREYA_TYPE_BOOL &&
            arg_type->kind != FREYA_TYPE_STRING &&
            arg_type->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            diag(checker, expr->span, "print cannot print a value of type %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer));
        }
        return make_type(checker, FREYA_TYPE_VOID, expr->span);
    }
    if (strcmp(name, "len") == 0) {
        FreyaType *arg_type;
        if (expr->args.count != 1) {
            diag(checker, expr->span, "len expects 1 argument, found %zu",
                 expr->args.count);
            return make_type(checker, FREYA_TYPE_INT, expr->span);
        }
        arg_type = check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (arg_type->kind != FREYA_TYPE_STRING &&
            arg_type->kind != FREYA_TYPE_ARRAY &&
            arg_type->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            diag(checker, expr->span,
                 "len expects a string or array, found %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer));
        }
        return make_type(checker, FREYA_TYPE_INT, expr->span);
    }
    if (strcmp(name, "int") == 0 || strcmp(name, "float") == 0) {
        FreyaType *arg_type;
        int to_int = strcmp(name, "int") == 0;
        if (expr->args.count != 1) {
            diag(checker, expr->span, "%s expects 1 argument, found %zu",
                 name, expr->args.count);
            return make_type(checker,
                             to_int ? FREYA_TYPE_INT : FREYA_TYPE_FLOAT,
                             expr->span);
        }
        arg_type = check_expr(
            checker, *(FreyaExpr **)freya_vec_get(&expr->args, 0), NULL);
        if (arg_type->kind != FREYA_TYPE_INT &&
            arg_type->kind != FREYA_TYPE_FLOAT &&
            arg_type->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            diag(checker, expr->span, "cannot convert %s to %s",
                 freya_type_name(arg_type, name_buffer, sizeof name_buffer),
                 name);
        }
        return make_type(checker,
                         to_int ? FREYA_TYPE_INT : FREYA_TYPE_FLOAT,
                         expr->span);
    }
    {
        const FreyaFunction *function = find_function(checker, name);
        if (function == NULL) {
            diag(checker, expr->span, "unknown function '%s'", name);
            for (i = 0; i < expr->args.count; i++) {
                check_expr(checker,
                           *(FreyaExpr **)freya_vec_get(&expr->args, i),
                           NULL);
            }
            return error_type(checker, expr->span);
        }
        if (function->type_params.count == 0 &&
            expr->type_args.count > 0) {
            diag(checker, expr->span, "function '%s' is not generic",
                 name);
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count != function->type_params.count) {
            diag(checker, expr->span,
                 "generic function '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 name, function->type_params.count,
                 expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        if (expr->args.count != function->params.count) {
            diag(checker, expr->span,
                 "function '%s' expects %zu argument(s), found %zu", name,
                 function->params.count, expr->args.count);
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaType *expected = NULL;
            FreyaType *actual;
            if (i < function->params.count) {
                expected = ((const FreyaParam *)freya_vec_get(
                                &function->params, i))
                               ->type;
                if (function->type_params.count > 0 &&
                    expr->type_args.count ==
                        function->type_params.count) {
                    expected = substitute_type(checker, expected,
                                               &function->type_params,
                                               &expr->type_args);
                }
            }
            actual = check_expr(
                checker, *(FreyaExpr **)freya_vec_get(&expr->args, i),
                expected);
            if (expected != NULL) {
                expect_type(checker,
                            (*(FreyaExpr **)freya_vec_get(&expr->args, i))
                                ->span,
                            expected, actual, "argument type mismatch");
            }
        }
        if (function->type_params.count > 0 &&
            expr->type_args.count == function->type_params.count) {
            return substitute_type(checker, function->return_type,
                                   &function->type_params,
                                   &expr->type_args);
        }
        return function->return_type;
    }
}

static FreyaType *check_binary(Checker *checker, FreyaExpr *expr) {
    FreyaType *left = check_expr(checker, expr->left, NULL);
    FreyaType *right = check_expr(checker, expr->right, NULL);
    char left_name[160];
    char right_name[160];
    if (left->kind == FREYA_TYPE_ERROR || right->kind == FREYA_TYPE_ERROR) {
        return error_type(checker, expr->span);
    }
    switch (expr->op) {
    case FREYA_OP_AND:
    case FREYA_OP_OR:
        if (left->kind != FREYA_TYPE_BOOL ||
            right->kind != FREYA_TYPE_BOOL) {
            diag(checker, expr->span,
                 "logical operators require bool operands, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return make_type(checker, FREYA_TYPE_BOOL, expr->span);
    case FREYA_OP_EQ:
    case FREYA_OP_NE:
        if (!freya_type_equal(left, right) ||
            left->kind == FREYA_TYPE_ARRAY ||
            left->kind == FREYA_TYPE_STRUCT ||
            left->kind == FREYA_TYPE_PARAM ||
            left->kind == FREYA_TYPE_VOID) {
            diag(checker, expr->span,
                 "equality requires two values of the same scalar type, "
                 "found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return make_type(checker, FREYA_TYPE_BOOL, expr->span);
    case FREYA_OP_LT:
    case FREYA_OP_LE:
    case FREYA_OP_GT:
    case FREYA_OP_GE:
        if (!freya_type_equal(left, right) ||
            (left->kind != FREYA_TYPE_INT &&
             left->kind != FREYA_TYPE_FLOAT &&
             left->kind != FREYA_TYPE_STRING)) {
            diag(checker, expr->span,
                 "comparison requires two int, two float, or two string "
                 "operands, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
        }
        return make_type(checker, FREYA_TYPE_BOOL, expr->span);
    case FREYA_OP_ADD:
        if (left->kind == FREYA_TYPE_STRING &&
            right->kind == FREYA_TYPE_STRING) {
            return make_type(checker, FREYA_TYPE_STRING, expr->span);
        }
        /* fall through */
    case FREYA_OP_SUB:
    case FREYA_OP_MUL:
    case FREYA_OP_DIV:
        if (!freya_type_equal(left, right) ||
            (left->kind != FREYA_TYPE_INT &&
             left->kind != FREYA_TYPE_FLOAT)) {
            diag(checker, expr->span,
                 "arithmetic requires two int or two float operands "
                 "(no implicit conversion), found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return error_type(checker, expr->span);
        }
        return left;
    case FREYA_OP_MOD:
        if (left->kind != FREYA_TYPE_INT ||
            right->kind != FREYA_TYPE_INT) {
            diag(checker, expr->span,
                 "%% requires int operands, found %s and %s",
                 freya_type_name(left, left_name, sizeof left_name),
                 freya_type_name(right, right_name, sizeof right_name));
            return error_type(checker, expr->span);
        }
        return left;
    default:
        return error_type(checker, expr->span);
    }
}

static FreyaType *check_expr(Checker *checker, FreyaExpr *expr,
                             FreyaType *expected) {
    FreyaType *result;
    size_t i;
    switch (expr->kind) {
    case FREYA_EXPR_INT:
        result = make_type(checker, FREYA_TYPE_INT, expr->span);
        break;
    case FREYA_EXPR_FLOAT:
        result = make_type(checker, FREYA_TYPE_FLOAT, expr->span);
        break;
    case FREYA_EXPR_BOOL:
        result = make_type(checker, FREYA_TYPE_BOOL, expr->span);
        break;
    case FREYA_EXPR_STRING:
        result = make_type(checker, FREYA_TYPE_STRING, expr->span);
        break;
    case FREYA_EXPR_NAME: {
        const Symbol *symbol = find_symbol(checker, expr->text);
        if (symbol == NULL) {
            diag(checker, expr->span, "unknown variable '%s'", expr->text);
            result = error_type(checker, expr->span);
        } else {
            result = symbol->type;
        }
        break;
    }
    case FREYA_EXPR_UNARY: {
        FreyaType *operand = check_expr(checker, expr->left, NULL);
        if (expr->op == FREYA_OP_NOT) {
            if (operand->kind != FREYA_TYPE_BOOL &&
                operand->kind != FREYA_TYPE_ERROR) {
                diag(checker, expr->span, "not requires a bool operand");
            }
            result = make_type(checker, FREYA_TYPE_BOOL, expr->span);
        } else {
            if (operand->kind != FREYA_TYPE_INT &&
                operand->kind != FREYA_TYPE_FLOAT &&
                operand->kind != FREYA_TYPE_ERROR) {
                diag(checker, expr->span,
                     "unary - requires an int or float operand");
                result = error_type(checker, expr->span);
            } else {
                result = operand;
            }
        }
        break;
    }
    case FREYA_EXPR_BINARY:
        result = check_binary(checker, expr);
        break;
    case FREYA_EXPR_CALL:
        result = check_call(checker, expr);
        break;
    case FREYA_EXPR_INDEX: {
        FreyaType *base = check_expr(checker, expr->left, NULL);
        FreyaType *index = check_expr(checker, expr->right, NULL);
        if (index->kind != FREYA_TYPE_INT &&
            index->kind != FREYA_TYPE_ERROR) {
            diag(checker, expr->right->span,
                 "array index must be int");
        }
        if (base->kind == FREYA_TYPE_ARRAY) {
            result = base->elem;
        } else {
            if (base->kind != FREYA_TYPE_ERROR) {
                char name_buffer[160];
                diag(checker, expr->span, "cannot index a value of type %s",
                     freya_type_name(base, name_buffer, sizeof name_buffer));
            }
            result = error_type(checker, expr->span);
        }
        break;
    }
    case FREYA_EXPR_FIELD: {
        FreyaType *base = check_expr(checker, expr->left, NULL);
        result = error_type(checker, expr->span);
        if (base->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *decl =
                find_struct(checker, base->struct_name);
            int found = 0;
            if (decl != NULL) {
                for (i = 0; i < decl->fields.count; i++) {
                    const FreyaStructField *field =
                        (const FreyaStructField *)freya_vec_get(
                            &decl->fields, i);
                    if (strcmp(field->name, expr->text) == 0) {
                        result = field->type;
                        if (decl->type_params.count > 0 &&
                            base->type_args.count ==
                                decl->type_params.count) {
                            result = substitute_type(
                                checker, result, &decl->type_params,
                                &base->type_args);
                        }
                        found = 1;
                        break;
                    }
                }
            }
            if (!found) {
                diag(checker, expr->span, "struct '%s' has no field '%s'",
                     base->struct_name, expr->text);
            }
        } else if (base->kind != FREYA_TYPE_ERROR) {
            char name_buffer[160];
            diag(checker, expr->span,
                 "field access requires a struct, found %s",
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
        if (expr->args.count == 0 && elem == NULL) {
            diag(checker, expr->span,
                 "cannot infer the element type of an empty array literal; "
                 "annotate the declaration");
            result = error_type(checker, expr->span);
            break;
        }
        for (i = 0; i < expr->args.count; i++) {
            FreyaExpr *element =
                *(FreyaExpr **)freya_vec_get(&expr->args, i);
            FreyaType *element_type = check_expr(checker, element, elem);
            if (elem == NULL) {
                elem = element_type;
            } else {
                expect_type(checker, element->span, elem, element_type,
                            "array element type mismatch");
            }
        }
        result = make_type(checker, FREYA_TYPE_ARRAY, expr->span);
        result->elem = elem;
        break;
    }
    case FREYA_EXPR_STRUCT_LITERAL: {
        const FreyaStructDecl *decl = find_struct(checker, expr->text);
        if (decl == NULL) {
            diag(checker, expr->span, "unknown struct '%s'", expr->text);
            for (i = 0; i < expr->fields.count; i++) {
                check_expr(checker,
                           ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))
                               ->value,
                           NULL);
            }
            result = error_type(checker, expr->span);
            break;
        }
        if (expr->module_alias != NULL) {
            diag(checker, expr->span, "unknown module '%s'",
                 expr->module_alias);
        }
        if (decl->type_params.count == 0 && expr->type_args.count > 0) {
            diag(checker, expr->span, "struct '%s' is not generic",
                 decl->name);
        }
        if (decl->type_params.count > 0 &&
            expr->type_args.count != decl->type_params.count) {
            diag(checker, expr->span,
                 "generic struct '%s' requires %zu explicit type "
                 "argument(s), found %zu",
                 decl->name, decl->type_params.count,
                 expr->type_args.count);
        }
        for (i = 0; i < expr->type_args.count; i++) {
            validate_type(
                checker,
                *(FreyaType **)freya_vec_get(&expr->type_args, i), 0,
                "a type argument");
        }
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaStructField *field =
                (const FreyaStructField *)freya_vec_get(&decl->fields, i);
            FreyaType *field_type = field->type;
            size_t j;
            int found = 0;
            if (decl->type_params.count > 0 &&
                expr->type_args.count == decl->type_params.count) {
                field_type = substitute_type(checker, field_type,
                                             &decl->type_params,
                                             &expr->type_args);
            }
            for (j = 0; j < expr->fields.count; j++) {
                FreyaFieldInit *init =
                    (FreyaFieldInit *)freya_vec_get(&expr->fields, j);
                if (strcmp(init->name, field->name) == 0) {
                    FreyaType *actual =
                        check_expr(checker, init->value, field_type);
                    expect_type(checker, init->value->span, field_type,
                                actual, "field type mismatch");
                    found = 1;
                }
            }
            if (!found) {
                diag(checker, expr->span,
                     "struct literal is missing field '%s'", field->name);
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
                diag(checker, init->span, "struct '%s' has no field '%s'",
                     decl->name, init->name);
                check_expr(checker, init->value, NULL);
            }
            if (duplicate) {
                diag(checker, init->span, "field '%s' is set twice",
                     init->name);
            }
        }
        result = make_type(checker, FREYA_TYPE_STRUCT, expr->span);
        result->struct_name = decl->name;
        for (i = 0; i < expr->type_args.count; i++) {
            FREYA_VEC_PUSH(checker->arena, &result->type_args, FreyaType *,
                           *(FreyaType **)freya_vec_get(&expr->type_args,
                                                        i));
        }
        break;
    }
    default:
        result = error_type(checker, expr->span);
        break;
    }
    expr->type = result;
    return result;
}

/* Checks an assignment target and returns its type. */
static FreyaType *check_target(Checker *checker, FreyaExpr *target) {
    FreyaExpr *root = target;
    const Symbol *symbol;
    while (root->kind == FREYA_EXPR_FIELD ||
           root->kind == FREYA_EXPR_INDEX) {
        root = root->left;
    }
    if (root->kind != FREYA_EXPR_NAME) {
        diag(checker, target->span,
             "the left side of an assignment must start from a variable");
    }
    if (root->kind == FREYA_EXPR_NAME) {
        symbol = find_symbol(checker, root->text);
        if (symbol != NULL && !symbol->mutable) {
            diag(checker, target->span,
                 "cannot assign to '%s' because it is immutable; "
                 "declare it with var to allow assignment",
                 root->text);
        }
    }
    return check_expr(checker, target, NULL);
}

/* Returns 1 when the block definitely returns on every path. */
static int check_block(Checker *checker, FreyaVec *body);

static int check_stmt(Checker *checker, FreyaStmt *stmt) {
    size_t i;
    switch (stmt->kind) {
    case FREYA_STMT_LET:
    case FREYA_STMT_VAR: {
        FreyaType *actual;
        validate_type(checker, stmt->declared, 0, "a variable");
        actual = check_expr(checker, stmt->expr, stmt->declared);
        expect_type(checker, stmt->expr->span, stmt->declared, actual,
                    "initializer type mismatch");
        declare_symbol(checker, stmt->name, stmt->declared,
                       stmt->kind == FREYA_STMT_VAR, stmt->span);
        return 0;
    }
    case FREYA_STMT_ASSIGN: {
        FreyaType *target_type = check_target(checker, stmt->target);
        FreyaType *actual = check_expr(checker, stmt->expr, target_type);
        expect_type(checker, stmt->expr->span, target_type, actual,
                    "assignment type mismatch");
        return 0;
    }
    case FREYA_STMT_EXPR:
        check_expr(checker, stmt->expr, NULL);
        return 0;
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
                    check_expr(checker, branch->condition, NULL);
                if (condition->kind != FREYA_TYPE_BOOL &&
                    condition->kind != FREYA_TYPE_ERROR) {
                    diag(checker, branch->condition->span,
                         "if condition must be bool");
                }
            } else {
                has_else = 1;
            }
            mark = scope_enter(checker);
            branch_returns = check_block(checker, &branch->body);
            scope_leave(checker, mark);
            if (!branch_returns) {
                all_return = 0;
            }
        }
        return has_else && all_return;
    }
    case FREYA_STMT_WHILE: {
        FreyaType *condition = check_expr(checker, stmt->expr, NULL);
        size_t mark;
        if (condition->kind != FREYA_TYPE_BOOL &&
            condition->kind != FREYA_TYPE_ERROR) {
            diag(checker, stmt->expr->span,
                 "while condition must be bool");
        }
        mark = scope_enter(checker);
        checker->loop_depth++;
        check_block(checker, &stmt->body);
        checker->loop_depth--;
        scope_leave(checker, mark);
        return 0;
    }
    case FREYA_STMT_FOR: {
        FreyaType *start;
        FreyaType *end;
        size_t mark;
        validate_type(checker, stmt->declared, 0, "a loop variable");
        if (stmt->declared->kind != FREYA_TYPE_INT) {
            diag(checker, stmt->declared->span,
                 "for loop variable must be int");
        }
        start = check_expr(checker, stmt->expr, NULL);
        end = check_expr(checker, stmt->range_end, NULL);
        if (start->kind != FREYA_TYPE_INT &&
            start->kind != FREYA_TYPE_ERROR) {
            diag(checker, stmt->expr->span,
                 "for range bounds must be int");
        }
        if (end->kind != FREYA_TYPE_INT &&
            end->kind != FREYA_TYPE_ERROR) {
            diag(checker, stmt->range_end->span,
                 "for range bounds must be int");
        }
        mark = scope_enter(checker);
        declare_symbol(checker, stmt->name, stmt->declared, 0, stmt->span);
        checker->loop_depth++;
        check_block(checker, &stmt->body);
        checker->loop_depth--;
        scope_leave(checker, mark);
        return 0;
    }
    case FREYA_STMT_BREAK:
        if (checker->loop_depth == 0) {
            diag(checker, stmt->span, "break outside a loop");
        }
        return 0;
    case FREYA_STMT_CONTINUE:
        if (checker->loop_depth == 0) {
            diag(checker, stmt->span, "continue outside a loop");
        }
        return 0;
    case FREYA_STMT_RETURN:
        if (checker->return_type->kind == FREYA_TYPE_VOID) {
            if (stmt->expr != NULL) {
                diag(checker, stmt->span,
                     "function '%s' returns void and cannot return a value",
                     checker->function_name);
                check_expr(checker, stmt->expr, NULL);
            }
        } else {
            if (stmt->expr == NULL) {
                char name_buffer[160];
                diag(checker, stmt->span,
                     "function '%s' must return a value of type %s",
                     checker->function_name,
                     freya_type_name(checker->return_type, name_buffer,
                                     sizeof name_buffer));
            } else {
                FreyaType *actual =
                    check_expr(checker, stmt->expr, checker->return_type);
                expect_type(checker, stmt->expr->span, checker->return_type,
                            actual, "return type mismatch");
            }
        }
        return 1;
    }
    return 0;
}

static int check_block(Checker *checker, FreyaVec *body) {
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

/* Detects struct types that contain themselves by value. */
static int struct_cycle(Checker *checker, const FreyaStructDecl *decl,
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
        if (field->type->kind == FREYA_TYPE_STRUCT) {
            const FreyaStructDecl *inner =
                find_struct(checker, field->type->struct_name);
            if (inner != NULL && struct_cycle(checker, inner, stack)) {
                stack->count--;
                return 1;
            }
        }
    }
    stack->count--;
    return 0;
}

static void validate_type_params(Checker *checker, const FreyaVec *params,
                                 const char *owner) {
    size_t i;
    size_t j;
    for (i = 0; i < params->count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(params, i);
        if (is_builtin_name(param->name) ||
            strcmp(param->name, "void") == 0 ||
            strcmp(param->name, "bool") == 0 ||
            strcmp(param->name, "string") == 0) {
            diag(checker, param->span,
                 "type parameter '%s' in %s shadows a builtin type",
                 param->name, owner);
        }
        if (find_struct(checker, param->name) != NULL) {
            diag(checker, param->span,
                 "type parameter '%s' in %s shadows a struct type",
                 param->name, owner);
        }
        for (j = 0; j < i; j++) {
            const FreyaTypeParam *other =
                (const FreyaTypeParam *)freya_vec_get(params, j);
            if (strcmp(param->name, other->name) == 0) {
                diag(checker, param->span,
                     "type parameter '%s' is declared twice in %s",
                     param->name, owner);
            }
        }
    }
}

int freya_check(FreyaArena *arena, FreyaProgram *program,
                FreyaDiagList *diags) {
    Checker checker;
    size_t i;
    size_t j;
    const FreyaFunction *main_function;
    checker.arena = arena;
    checker.program = program;
    checker.diags = diags;
    checker.scope_depth = 0;
    checker.loop_depth = 0;
    checker.return_type = NULL;
    checker.function_name = NULL;
    checker.type_params = NULL;
    freya_vec_init(&checker.symbols, sizeof(Symbol));

    for (i = 0; i < program->structs.count; i++) {
        FreyaStructDecl *decl =
            (FreyaStructDecl *)freya_vec_get(&program->structs, i);
        diags->current_file = decl->file;
        checker.type_params = &decl->type_params;
        validate_type_params(&checker, &decl->type_params, decl->name);
        for (j = 0; j < i; j++) {
            FreyaStructDecl *other =
                (FreyaStructDecl *)freya_vec_get(&program->structs, j);
            if (decl->name != NULL && other->name != NULL &&
                strcmp(decl->name, other->name) == 0) {
                diag(&checker, decl->span, "struct '%s' is already declared",
                     decl->name);
            }
        }
        if (decl->fields.count == 0) {
            diag(&checker, decl->span,
                 "struct '%s' must declare at least one field", decl->name);
        }
        for (j = 0; j < decl->fields.count; j++) {
            FreyaStructField *field =
                (FreyaStructField *)freya_vec_get(&decl->fields, j);
            size_t k;
            validate_type(&checker, field->type, 0, "a struct field");
            for (k = 0; k < j; k++) {
                FreyaStructField *other =
                    (FreyaStructField *)freya_vec_get(&decl->fields, k);
                if (strcmp(field->name, other->name) == 0) {
                    diag(&checker, field->span,
                         "field '%s' is declared twice in struct '%s'",
                         field->name, decl->name);
                }
            }
        }
        {
            FreyaVec stack;
            freya_vec_init(&stack, sizeof(const FreyaStructDecl *));
            if (struct_cycle(&checker, decl, &stack)) {
                diag(&checker, decl->span,
                     "struct '%s' contains itself by value", decl->name);
            }
        }
    }

    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        diags->current_file = function->file;
        checker.type_params = &function->type_params;
        validate_type_params(&checker, &function->type_params,
                             function->name);
        if (function->name != NULL && is_builtin_name(function->name)) {
            diag(&checker, function->span,
                 "'%s' is a builtin and cannot be redeclared",
                 function->name);
        }
        for (j = 0; j < i; j++) {
            FreyaFunction *other =
                (FreyaFunction *)freya_vec_get(&program->functions, j);
            if (function->name != NULL && other->name != NULL &&
                strcmp(function->name, other->name) == 0) {
                diag(&checker, function->span,
                     "function '%s' is already declared", function->name);
            }
        }
        validate_type(&checker, function->return_type, 1,
                      "a return type");
        for (j = 0; j < function->params.count; j++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, j);
            size_t k;
            validate_type(&checker, param->type, 0, "a parameter");
            for (k = 0; k < j; k++) {
                FreyaParam *other =
                    (FreyaParam *)freya_vec_get(&function->params, k);
                if (strcmp(param->name, other->name) == 0) {
                    diag(&checker, param->span,
                         "parameter '%s' is declared twice", param->name);
                }
            }
        }
    }

    checker.type_params = NULL;
    main_function = find_function(&checker, "main");
    if (main_function == NULL) {
        diag(&checker, freya_span_make(0, 0, 1, 1),
             "program has no main function; declare "
             "function main() -> void: or function main() -> int:");
    } else {
        diags->current_file = main_function->file;
        if (main_function->type_params.count != 0) {
            diag(&checker, main_function->span,
                 "main must not be generic");
        }
        if (main_function->params.count != 0) {
            diag(&checker, main_function->span,
                 "main must take no parameters");
        }
        if (main_function->return_type->kind != FREYA_TYPE_VOID &&
            main_function->return_type->kind != FREYA_TYPE_INT) {
            diag(&checker, main_function->span,
                 "main must return void or int");
        }
    }

    for (i = 0; i < program->functions.count; i++) {
        FreyaFunction *function =
            (FreyaFunction *)freya_vec_get(&program->functions, i);
        size_t mark;
        int definitely_returns;
        checker.return_type = function->return_type;
        checker.function_name = function->name;
        checker.type_params = &function->type_params;
        diags->current_file = function->file;
        checker.symbols.count = 0;
        checker.scope_depth = 0;
        for (j = 0; j < function->params.count; j++) {
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function->params, j);
            declare_symbol(&checker, param->name, param->type, 0,
                           param->span);
        }
        mark = scope_enter(&checker);
        definitely_returns = check_block(&checker, &function->body);
        scope_leave(&checker, mark);
        if (function->return_type->kind != FREYA_TYPE_VOID &&
            !definitely_returns) {
            char name_buffer[160];
            diag(&checker, function->span,
                 "function '%s' may finish without returning %s",
                 function->name,
                 freya_type_name(function->return_type, name_buffer,
                                 sizeof name_buffer));
        }
    }

    checker.type_params = NULL;
    diags->current_file = NULL;
    return !freya_diag_has_errors(diags);
}
