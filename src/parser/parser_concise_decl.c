#include "parser/internal.h"

#include <ctype.h>
#include <string.h>

/* Concise declarations: equation functions with local
   parameter inference from patterns and first constraining
   uses. Desugars to ordinary functions and match. */

/* Local inference for equation parameters: the first
   constraining use of the parameter in guards and body.
   Numeric uses default to int, iterator receivers to an array
   of the closure element type. No constraint means NULL and
   the checker asks for an annotation. */
typedef struct {
    Parser *parser;
    const char *name;
    FreyaType *found;
    int numeric;
} InferScan;

static void scan_expr(InferScan *scan, FreyaExpr *expr);
static void scan_stmt(InferScan *scan, FreyaStmt *stmt);

static int is_name(const FreyaExpr *expr, const char *name) {
    return expr != NULL && expr->kind == FREYA_EXPR_NAME &&
           expr->text != NULL && strcmp(expr->text, name) == 0;
}

static void scan_binary(InferScan *scan, FreyaExpr *expr) {
    FreyaExpr *other = NULL;
    if (is_name(expr->left, scan->name)) {
        other = expr->right;
    } else if (is_name(expr->right, scan->name)) {
        other = expr->left;
    }
    if (other != NULL) {
        FreyaType *type = freya_parser_concise_literal_type(scan->parser, other);
        if (type != NULL && scan->found == NULL) {
            scan->found = type;
        }
        if (expr->op == FREYA_OP_ADD || expr->op == FREYA_OP_SUB ||
            expr->op == FREYA_OP_MUL || expr->op == FREYA_OP_DIV ||
            expr->op == FREYA_OP_MOD || expr->op == FREYA_OP_POW ||
            expr->op == FREYA_OP_FLOOR_DIV) {
            scan->numeric = 1;
        }
    }
}

static void scan_method(InferScan *scan, FreyaExpr *expr) {
    static const char *const ITERATOR_METHODS[] = {
        "map", "filter", "take", "skip", "enumerate", "zip",
        "collect", "count", "sum", "any", "all", "find",
        "for_each", "fold", "reduce",
    };
    static const char *const STRING_METHODS[] = {
        "split", "trim", "starts_with", "ends_with", "contains",
        "replace", "upper", "lower", "parse_int", "parse_float",
        "byte_len", "bytes", "byte_at", "chars",
    };
    static const char *const CLOSURE_METHODS[] = {
        "map", "filter", "any", "all", "find",
    };
    static const char *const ELEM_METHODS[] = {
        "push", "contains",
    };
    if (!is_name(expr->left, scan->name) || expr->text == NULL) {
        return;
    }
    if (FREYA_PARSER_TEXT_IN(expr->text, ITERATOR_METHODS)) {
        FreyaType *elem = freya_parser_new_type(
            scan->parser, FREYA_TYPE_INT, expr->span);
        if (expr->args.count > 0 &&
            FREYA_PARSER_TEXT_IN(expr->text, CLOSURE_METHODS)) {
            elem = freya_parser_concise_closure_elem(
                scan->parser,
                *(FreyaExpr **)freya_vec_get(&expr->args, 0),
                expr->span);
        }
        if (scan->found == NULL) {
            scan->found = freya_parser_make_array_type(
                scan->parser, elem, expr->span);
        }
        return;
    }
    if (FREYA_PARSER_TEXT_IN(expr->text, STRING_METHODS) &&
        scan->found == NULL) {
        scan->found = freya_parser_new_type(
            scan->parser, FREYA_TYPE_STRING, expr->span);
        return;
    }
    if (FREYA_PARSER_TEXT_IN(expr->text, ELEM_METHODS) &&
        expr->args.count > 0 && scan->found == NULL) {
        FreyaType *elem = freya_parser_concise_literal_type(
            scan->parser,
            *(FreyaExpr **)freya_vec_get(&expr->args, 0));
        if (elem != NULL) {
            scan->found = freya_parser_make_array_type(scan->parser, elem, expr->span);
        }
    }
}

static void scan_expr(InferScan *scan, FreyaExpr *expr) {
    size_t i;
    if (expr == NULL) {
        return;
    }
    if (expr->kind == FREYA_EXPR_BINARY) {
        scan_binary(scan, expr);
    }
    if (expr->kind == FREYA_EXPR_METHOD_CALL) {
        scan_method(scan, expr);
    }
    if (expr->kind == FREYA_EXPR_UNARY &&
        is_name(expr->left, scan->name)) {
        if (expr->op == FREYA_OP_NOT && scan->found == NULL) {
            scan->found = freya_parser_new_type(scan->parser, FREYA_TYPE_BOOL,
                                    expr->span);
        } else {
            scan->numeric = 1;
        }
    }
    if (expr->kind == FREYA_EXPR_TERNARY &&
        is_name(expr->left, scan->name) && scan->found == NULL) {
        scan->found =
            freya_parser_new_type(scan->parser, FREYA_TYPE_BOOL, expr->span);
    }
    if (expr->kind == FREYA_EXPR_INDEX) {
        if (is_name(expr->left, scan->name) && scan->found == NULL) {
            scan->found = freya_parser_make_array_type(
                scan->parser,
                freya_parser_new_type(scan->parser, FREYA_TYPE_INT, expr->span),
                expr->span);
        }
        if (is_name(expr->right, scan->name)) {
            scan->numeric = 1;
        }
    }
    if (expr->kind == FREYA_EXPR_CALL && expr->left != NULL &&
        expr->left->kind == FREYA_EXPR_NAME &&
        expr->left->text != NULL &&
        strcmp(expr->left->text, "sqrt") == 0 &&
        expr->args.count == 1 &&
        is_name(*(FreyaExpr **)freya_vec_get(&expr->args, 0),
                scan->name) &&
        scan->found == NULL) {
        scan->found =
            freya_parser_new_type(scan->parser, FREYA_TYPE_FLOAT, expr->span);
    }
    scan_expr(scan, expr->left);
    scan_expr(scan, expr->right);
    for (i = 0; i < expr->args.count; i++) {
        scan_expr(scan,
                  *(FreyaExpr **)freya_vec_get(&expr->args, i));
    }
    for (i = 0; i < expr->fields.count; i++) {
        scan_expr(scan,
                  ((FreyaFieldInit *)freya_vec_get(&expr->fields, i))
                      ->value);
    }
    for (i = 0; i < expr->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&expr->arms, i);
        size_t j;
        scan_expr(scan, arm->guard);
        scan_expr(scan, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&arm->body, j));
        }
    }
    if (expr->kind == FREYA_EXPR_LAMBDA && expr->lambda != NULL) {
        int shadowed = 0;
        for (i = 0; i < expr->lambda->params.count; i++) {
            FreyaParam *param = (FreyaParam *)freya_vec_get(
                &expr->lambda->params, i);
            if (strcmp(param->name, scan->name) == 0) {
                shadowed = 1;
            }
        }
        if (!shadowed) {
            for (i = 0; i < expr->lambda->body.count; i++) {
                scan_stmt(scan, *(FreyaStmt **)freya_vec_get(
                                    &expr->lambda->body, i));
            }
        }
    }
}

static void scan_stmt(InferScan *scan, FreyaStmt *stmt) {
    size_t i;
    if (stmt == NULL) {
        return;
    }
    scan_expr(scan, stmt->expr);
    scan_expr(scan, stmt->target);
    for (i = 0; i < stmt->body.count; i++) {
        scan_stmt(scan, *(FreyaStmt **)freya_vec_get(&stmt->body, i));
    }
    for (i = 0; i < stmt->branches.count; i++) {
        FreyaBranch *branch =
            (FreyaBranch *)freya_vec_get(&stmt->branches, i);
        size_t j;
        scan_expr(scan, branch->condition);
        for (j = 0; j < branch->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&branch->body, j));
        }
    }
    for (i = 0; i < stmt->arms.count; i++) {
        FreyaMatchArm *arm =
            (FreyaMatchArm *)freya_vec_get(&stmt->arms, i);
        size_t j;
        scan_expr(scan, arm->guard);
        scan_expr(scan, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&arm->body, j));
        }
    }
    for (i = 0; i < stmt->select_arms.count; i++) {
        FreyaSelectArm *arm =
            (FreyaSelectArm *)freya_vec_get(&stmt->select_arms, i);
        size_t j;
        scan_expr(scan, arm->channel);
        scan_expr(scan, arm->value);
        for (j = 0; j < arm->body.count; j++) {
            scan_stmt(scan,
                      *(FreyaStmt **)freya_vec_get(&arm->body, j));
        }
    }
}

FreyaType *freya_parser_concise_infer_from_uses(Parser *parser, const char *name,
                                  FreyaVec *guards,
                                  FreyaVec *bodies,
                                  FreyaSpan span) {
    InferScan scan;
    size_t i;
    scan.parser = parser;
    scan.name = name;
    scan.found = NULL;
    scan.numeric = 0;
    for (i = 0; i < guards->count; i++) {
        scan_expr(&scan, *(FreyaExpr **)freya_vec_get(guards, i));
    }
    for (i = 0; i < bodies->count; i++) {
        scan_expr(&scan, *(FreyaExpr **)freya_vec_get(bodies, i));
    }
    if (scan.found != NULL) {
        return scan.found;
    }
    if (scan.numeric) {
        return freya_parser_new_type(parser, FREYA_TYPE_INT, span);
    }
    return NULL;
}

static FreyaPattern *clone_pattern(Parser *parser,
                                   const FreyaPattern *pattern) {
    FreyaPattern *copy;
    size_t i;
    if (pattern == NULL) {
        return NULL;
    }
    copy = freya_parser_new_pattern(parser, pattern->kind,
                                    pattern->span);
    *copy = *pattern;
    freya_vec_init(&copy->fields, sizeof(FreyaPatternField));
    freya_vec_init(&copy->elems, sizeof(FreyaPattern *));
    copy->sub = clone_pattern(parser, pattern->sub);
    for (i = 0; i < pattern->fields.count; i++) {
        FreyaPatternField field =
            *(FreyaPatternField *)freya_vec_get(&pattern->fields, i);
        field.pattern = clone_pattern(parser, field.pattern);
        FREYA_VEC_PUSH(parser->arena, &copy->fields,
                       FreyaPatternField, field);
    }
    for (i = 0; i < pattern->elems.count; i++) {
        FREYA_VEC_PUSH(
            parser->arena, &copy->elems, FreyaPattern *,
            clone_pattern(parser, *(FreyaPattern **)freya_vec_get(
                                      &pattern->elems, i)));
    }
    return copy;
}

/* One equation parameter: a pattern, with variant application
   (Some x) and an optional annotation on a plain binding. */
static FreyaPattern *parse_equation_pattern(Parser *parser,
                                            FreyaType **annotation) {
    FreyaPattern *pattern;
    *annotation = NULL;
    if (match(parser, FREYA_TOK_LPAREN)) {
        skip_newlines(parser);
        pattern = parse_equation_pattern(parser, annotation);
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            FreyaPattern *tuple = freya_parser_new_pattern(
                parser, FREYA_PATTERN_TUPLE, pattern->span);
            FreyaType *ignored;
            FREYA_VEC_PUSH(parser->arena, &tuple->elems,
                           FreyaPattern *, pattern);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FREYA_VEC_PUSH(
                    parser->arena, &tuple->elems, FreyaPattern *,
                    parse_equation_pattern(parser, &ignored));
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            pattern = tuple;
        }
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_RPAREN,
                            "')' after the equation pattern");
        return pattern;
    }
    pattern = freya_parser_parse_pattern(parser);
    if (pattern->kind == FREYA_PATTERN_VARIANT &&
        pattern->sub == NULL &&
        (check(parser, FREYA_TOK_IDENT) ||
         check(parser, FREYA_TOK_INT) ||
         check(parser, FREYA_TOK_STRING) ||
         check(parser, FREYA_TOK_LPAREN))) {
        FreyaType *ignored;
        pattern->sub = parse_equation_pattern(parser, &ignored);
        return pattern;
    }
    if (pattern->kind == FREYA_PATTERN_NAME &&
        pattern->name != NULL &&
        isupper((unsigned char)pattern->name[0]) &&
        (check(parser, FREYA_TOK_IDENT) ||
         check(parser, FREYA_TOK_INT) ||
         check(parser, FREYA_TOK_STRING) ||
         check(parser, FREYA_TOK_LPAREN))) {
        FreyaPattern *variant = freya_parser_new_pattern(
            parser, FREYA_PATTERN_VARIANT, pattern->span);
        FreyaType *ignored;
        variant->name = pattern->name;
        variant->sub = parse_equation_pattern(parser, &ignored);
        return variant;
    }
    if ((pattern->kind == FREYA_PATTERN_NAME ||
         pattern->kind == FREYA_PATTERN_BINDING) &&
        check(parser, FREYA_TOK_COLON) &&
        peek_at(parser, 1)->kind != FREYA_TOK_COLON) {
        /* x: int annotation; a following '=' or '|' confirms
           it, otherwise the colon belongs to the caller. */
        size_t ahead = 1;
        int depth = 0;
        while (peek_at(parser, ahead)->kind != FREYA_TOK_NEWLINE &&
               peek_at(parser, ahead)->kind != FREYA_TOK_EOF) {
            FreyaTokenKind kind = peek_at(parser, ahead)->kind;
            if (kind == FREYA_TOK_LT || kind == FREYA_TOK_LBRACKET ||
                kind == FREYA_TOK_LPAREN) {
                depth++;
            } else if (kind == FREYA_TOK_GT ||
                       kind == FREYA_TOK_RBRACKET ||
                       kind == FREYA_TOK_RPAREN) {
                depth--;
            } else if (depth == 0 &&
                       (kind == FREYA_TOK_ASSIGN ||
                        kind == FREYA_TOK_PIPE)) {
                advance(parser); /* : */
                *annotation = freya_parser_parse_type(parser);
                break;
            }
            ahead++;
        }
    }
    return pattern;
}

static FreyaType *fresh_type_param(Parser *parser,
                                   FreyaFunction *function,
                                   FreyaSpan span) {
    char buffer[32];
    FreyaTypeParam param;
    snprintf(buffer, sizeof buffer, "$T%zu",
             function->type_params.count);
    memset(&param, 0, sizeof param);
    param.name = freya_arena_strdup(parser->arena, buffer);
    param.span = span;
    freya_vec_init(&param.bounds, sizeof(FreyaBound));
    FREYA_VEC_PUSH(parser->arena, &function->type_params,
                   FreyaTypeParam, param);
    {
        FreyaType *type =
            freya_parser_new_type(parser, FREYA_TYPE_PARAM, span);
        type->struct_name = param.name;
        return type;
    }
}

/* Parameter type a pattern shape determines, or NULL. */
static FreyaType *pattern_type(Parser *parser,
                               FreyaFunction *function,
                               const FreyaPattern *pattern) {
    size_t i;
    switch (pattern->kind) {
    case FREYA_PATTERN_LITERAL:
        return freya_parser_new_type(parser, pattern->literal_kind,
                         pattern->span);
    case FREYA_PATTERN_RANGE:
        return freya_parser_new_type(parser, FREYA_TYPE_INT, pattern->span);
    case FREYA_PATTERN_VARIANT:
        if (pattern->name != NULL &&
            (strcmp(pattern->name, "Some") == 0 ||
             strcmp(pattern->name, "None") == 0)) {
            return freya_parser_make_generic_type(
                parser, FREYA_TYPE_ENUM, "Option",
                fresh_type_param(parser, function, pattern->span),
                NULL, pattern->span);
        }
        if (pattern->name != NULL &&
            (strcmp(pattern->name, "Ok") == 0 ||
             strcmp(pattern->name, "Err") == 0)) {
            return freya_parser_make_generic_type(
                parser, FREYA_TYPE_ENUM, "Result",
                fresh_type_param(parser, function, pattern->span),
                fresh_type_param(parser, function, pattern->span),
                pattern->span);
        }
        if (pattern->qualifier != NULL) {
            return freya_parser_make_generic_type(parser, FREYA_TYPE_ENUM,
                                pattern->qualifier, NULL, NULL,
                                pattern->span);
        }
        return NULL;
    case FREYA_PATTERN_STRUCT:
        return freya_parser_make_named_type(parser, pattern->name, pattern->span);
    case FREYA_PATTERN_TUPLE: {
        FreyaType *tuple = freya_parser_new_type(parser, FREYA_TYPE_TUPLE,
                                     pattern->span);
        for (i = 0; i < pattern->elems.count; i++) {
            FreyaType *elem = pattern_type(
                parser, function,
                *(FreyaPattern **)freya_vec_get(&pattern->elems, i));
            if (elem == NULL) {
                elem = fresh_type_param(parser, function,
                                        pattern->span);
            }
            FREYA_VEC_PUSH(parser->arena, &tuple->params,
                           FreyaType *, elem);
        }
        return tuple;
    }
    case FREYA_PATTERN_AT:
        return pattern_type(parser, function, pattern->sub);
    default:
        return NULL;
    }
}

typedef struct {
    FreyaVec patterns; /* FreyaPattern* per parameter */
    FreyaVec annotations; /* FreyaType* or NULL per parameter */
    FreyaExpr *guard;
    FreyaExpr *body;
} Equation;

static int at_equation(const Parser *parser, const char *name) {
    size_t ahead = 0;
    int depth = 0;
    if (!check(parser, FREYA_TOK_IDENT) ||
        strcmp(peek(parser)->text, name) != 0) {
        return 0;
    }
    while (peek_at(parser, ahead)->kind != FREYA_TOK_NEWLINE &&
           peek_at(parser, ahead)->kind != FREYA_TOK_EOF) {
        FreyaTokenKind kind = peek_at(parser, ahead)->kind;
        if (kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
            kind == FREYA_TOK_LBRACE) {
            depth++;
        } else if (kind == FREYA_TOK_RPAREN ||
                   kind == FREYA_TOK_RBRACKET ||
                   kind == FREYA_TOK_RBRACE) {
            depth--;
        } else if (depth == 0 && kind == FREYA_TOK_ASSIGN) {
            return 1;
        }
        ahead++;
    }
    /* Guard lines may follow the equation header:
       classify x
           | x < 0 = "negative" */
    while (peek_at(parser, ahead)->kind == FREYA_TOK_NEWLINE) {
        ahead++;
    }
    return peek_at(parser, ahead)->kind == FREYA_TOK_PIPE;
}

int freya_parser_at_concise_decl(const Parser *parser) {
    const FreyaToken *name = peek(parser);
    if (!check(parser, FREYA_TOK_IDENT)) {
        return 0;
    }
    {
        static const char *const DECLARATION_WORDS[] = {
            "enable", "class", "macro_rules", "template", "macro",
            "comptime", "repr", "test", "setup", "teardown",
        };
        if (FREYA_PARSER_TEXT_IN(name->text, DECLARATION_WORDS)) {
            return 0;
        }
    }
    return at_equation(parser, name->text);
}

/* A true or otherwise guard is the unguarded arm, which is
   what makes the equation set exhaustive. */
static FreyaExpr *normalize_guard(FreyaExpr *guard) {
    if (guard != NULL &&
        ((guard->kind == FREYA_EXPR_BOOL && guard->bool_value) ||
         (guard->kind == FREYA_EXPR_NAME && guard->text != NULL &&
          strcmp(guard->text, "otherwise") == 0))) {
        return NULL;
    }
    return guard;
}

void freya_parser_concise_parse_equations(Parser *parser, FreyaProgram *program,
                            const FreyaToken *name, int is_pub) {
    FreyaFunction function;
    FreyaVec equations;
    size_t arity = 0;
    size_t i;
    freya_parser_init_function(&function, name->text, name->span);
    function.is_pub = is_pub;
    function.return_inferred = 1;
    function.return_type =
        freya_parser_new_type(parser, FREYA_TYPE_ERROR, name->span);
    freya_vec_init(&equations, sizeof(Equation));
    for (;;) {
        Equation equation;
        FreyaVec first_patterns;
        FreyaVec first_annotations;
        advance(parser); /* name */
        freya_vec_init(&equation.patterns, sizeof(FreyaPattern *));
        freya_vec_init(&equation.annotations, sizeof(FreyaType *));
        parser->no_application++;
        while (!check(parser, FREYA_TOK_ASSIGN) &&
               !check(parser, FREYA_TOK_PIPE) &&
               !check(parser, FREYA_TOK_NEWLINE) &&
               !check(parser, FREYA_TOK_EOF)) {
            FreyaType *annotation;
            FreyaPattern *pattern =
                parse_equation_pattern(parser, &annotation);
            FREYA_VEC_PUSH(parser->arena, &equation.patterns,
                           FreyaPattern *, pattern);
            FREYA_VEC_PUSH(parser->arena, &equation.annotations,
                           FreyaType *, annotation);
        }
        parser->no_application--;
        if (equations.count == 0) {
            arity = equation.patterns.count;
        } else if (equation.patterns.count != arity) {
            freya_parser_error_at(
                parser, name->span, FREYA_DIAG_PARSE_INVALID_DECLARATION,
                "every equation of a concise definition takes "
                "the same number of parameters");
        }
        first_patterns = equation.patterns;
        first_annotations = equation.annotations;
        for (;;) {
            Equation arm;
            arm.patterns = first_patterns;
            arm.annotations = first_annotations;
            arm.guard = NULL;
            {
                size_t saved = parser->pos;
                skip_newlines(parser);
                if (!check(parser, FREYA_TOK_PIPE)) {
                    parser->pos = saved;
                }
            }
            if (match(parser, FREYA_TOK_PIPE)) {
                skip_newlines(parser);
                parser->depth++;
                arm.guard = normalize_guard(
                    freya_parser_parse_expr(parser));
                parser->depth--;
            }
            freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                                "'=' before the equation body");
            skip_newlines(parser);
            parser->depth++;
            arm.body = freya_parser_parse_expr(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &equations, Equation,
                           arm);
            /* Guard lines continue on following lines. */
            {
                size_t saved = parser->pos;
                skip_newlines(parser);
                if (check(parser, FREYA_TOK_PIPE)) {
                    parser->pos = saved;
                    continue;
                }
                parser->pos = saved;
            }
            break;
        }
        {
            size_t saved = parser->pos;
            skip_newlines(parser);
            if (!at_equation(parser, name->text)) {
                parser->pos = saved;
                break;
            }
        }
    }
    /* Parameters: synthetic names, types from annotation,
       pattern shape, or constraining uses. */
    for (i = 0; i < arity; i++) {
        FreyaParam param;
        char buffer[32];
        FreyaVec guards;
        FreyaVec bodies;
        size_t e;
        memset(&param, 0, sizeof param);
        snprintf(buffer, sizeof buffer, "$p%zu", i);
        param.name = freya_arena_strdup(parser->arena, buffer);
        param.span = name->span;
        param.is_inferred = 1;
        freya_vec_init(&guards, sizeof(FreyaExpr *));
        freya_vec_init(&bodies, sizeof(FreyaExpr *));
        for (e = 0; e < equations.count; e++) {
            Equation *equation =
                (Equation *)freya_vec_get(&equations, e);
            FreyaPattern *pattern;
            FreyaType *annotation;
            if (equation->guard != NULL) {
                FREYA_VEC_PUSH(parser->arena, &guards, FreyaExpr *,
                               equation->guard);
            }
            FREYA_VEC_PUSH(parser->arena, &bodies, FreyaExpr *,
                           equation->body);
            if (i >= equation->patterns.count) {
                continue;
            }
            pattern = *(FreyaPattern **)freya_vec_get(
                &equation->patterns, i);
            annotation = *(FreyaType **)freya_vec_get(
                &equation->annotations, i);
            if (param.type == NULL && annotation != NULL) {
                param.type = annotation;
                param.is_inferred = 0;
            }
            if (param.type == NULL) {
                param.type =
                    pattern_type(parser, &function, pattern);
            }
            if (param.type == NULL &&
                (pattern->kind == FREYA_PATTERN_NAME ||
                 pattern->kind == FREYA_PATTERN_BINDING) &&
                pattern->name != NULL &&
                strcmp(pattern->name, "_") != 0) {
                param.type = freya_parser_concise_infer_from_uses(parser, pattern->name,
                                             &guards, &bodies,
                                             name->span);
            }
        }
        FREYA_VEC_PUSH(parser->arena, &function.params, FreyaParam,
                       param);
    }
    /* A plain parameter returned by one equation takes the
       type another equation returns: unwrap_or d (Some x) = x
       and unwrap_or d None = d pin d to the payload type. */
    for (i = 0; i < arity; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function.params, i);
        size_t e;
        int returned = 0;
        if (param->type != NULL) {
            continue;
        }
        for (e = 0; e < equations.count; e++) {
            Equation *equation =
                (Equation *)freya_vec_get(&equations, e);
            FreyaPattern *pattern;
            if (i >= equation->patterns.count) {
                continue;
            }
            pattern = *(FreyaPattern **)freya_vec_get(
                &equation->patterns, i);
            if ((pattern->kind == FREYA_PATTERN_NAME ||
                 pattern->kind == FREYA_PATTERN_BINDING) &&
                pattern->name != NULL &&
                is_name(equation->body, pattern->name)) {
                returned = 1;
            }
        }
        if (!returned) {
            continue;
        }
        for (e = 0; e < equations.count && param->type == NULL;
             e++) {
            Equation *equation =
                (Equation *)freya_vec_get(&equations, e);
            size_t j;
            FreyaType *literal =
                freya_parser_concise_literal_type(parser, equation->body);
            if (literal != NULL) {
                param->type = literal;
                break;
            }
            if (equation->body->kind != FREYA_EXPR_NAME ||
                equation->body->text == NULL) {
                continue;
            }
            for (j = 0; j < arity && j < equation->patterns.count;
                 j++) {
                FreyaPattern *pattern =
                    *(FreyaPattern **)freya_vec_get(
                        &equation->patterns, j);
                FreyaParam *other =
                    (FreyaParam *)freya_vec_get(&function.params, j);
                if (pattern->kind == FREYA_PATTERN_VARIANT &&
                    pattern->sub != NULL &&
                    (pattern->sub->kind ==
                         FREYA_PATTERN_NAME ||
                     pattern->sub->kind ==
                         FREYA_PATTERN_BINDING) &&
                    pattern->sub->name != NULL &&
                    strcmp(pattern->sub->name,
                           equation->body->text) == 0 &&
                    other->type != NULL &&
                    other->type->type_args.count > 0) {
                    param->type = *(FreyaType **)freya_vec_get(
                        &other->type->type_args, 0);
                }
            }
        }
    }
    {
        FreyaStmt *stmt = freya_parser_new_stmt(
            parser, FREYA_STMT_RETURN, name->span);
        Equation *first = (Equation *)freya_vec_get(&equations, 0);
        if (equations.count == 1 && arity == 1 &&
            first->guard == NULL &&
            ((*(FreyaPattern **)freya_vec_get(&first->patterns, 0))
                     ->kind == FREYA_PATTERN_NAME ||
             (*(FreyaPattern **)freya_vec_get(&first->patterns, 0))
                     ->kind == FREYA_PATTERN_BINDING)) {
            FreyaPattern *pattern =
                *(FreyaPattern **)freya_vec_get(&first->patterns, 0);
            FreyaParam *param =
                (FreyaParam *)freya_vec_get(&function.params, 0);
            if (pattern->name != NULL &&
                strcmp(pattern->name, "_") != 0) {
                param->name = pattern->name;
            }
            stmt->expr = first->body;
        } else if (equations.count == 1 && arity == 0 &&
                   first->guard == NULL) {
            stmt->expr = first->body;
        } else {
            FreyaExpr *match_expr = freya_parser_new_expr(
                parser, FREYA_EXPR_MATCH, name->span);
            size_t e;
            if (arity == 1) {
                match_expr->left =
                    freya_parser_make_name_expr(parser, "$p0", name->span);
            } else {
                FreyaExpr *tuple = freya_parser_new_expr(
                    parser, FREYA_EXPR_TUPLE, name->span);
                for (i = 0; i < arity; i++) {
                    char buffer[32];
                    snprintf(buffer, sizeof buffer, "$p%zu", i);
                    FREYA_VEC_PUSH(
                        parser->arena, &tuple->args, FreyaExpr *,
                        freya_parser_make_name_expr(parser,
                                  freya_arena_strdup(parser->arena,
                                                     buffer),
                                  name->span));
                }
                match_expr->left = tuple;
            }
            for (e = 0; e < equations.count; e++) {
                Equation *equation =
                    (Equation *)freya_vec_get(&equations, e);
                FreyaMatchArm arm;
                memset(&arm, 0, sizeof arm);
                arm.span = name->span;
                arm.guard = equation->guard;
                arm.value = equation->body;
                freya_vec_init(&arm.body, sizeof(FreyaStmt *));
                if (arity == 1) {
                    arm.pattern = clone_pattern(
                        parser,
                        *(FreyaPattern **)freya_vec_get(
                            &equation->patterns, 0));
                } else {
                    FreyaPattern *tuple = freya_parser_new_pattern(
                        parser, FREYA_PATTERN_TUPLE, name->span);
                    for (i = 0; i < arity; i++) {
                        FREYA_VEC_PUSH(
                            parser->arena, &tuple->elems,
                            FreyaPattern *,
                            clone_pattern(
                                parser,
                                *(FreyaPattern **)freya_vec_get(
                                    &equation->patterns, i)));
                    }
                    arm.pattern = tuple;
                }
                FREYA_VEC_PUSH(parser->arena, &match_expr->arms,
                               FreyaMatchArm, arm);
            }
            stmt->expr = match_expr;
        }
        FREYA_VEC_PUSH(parser->arena, &function.body, FreyaStmt *,
                       stmt);
    }
    if (strcmp(name->text, "main") == 0 && arity == 0) {
        function.return_inferred = 0;
        function.return_type =
            freya_parser_new_type(parser, FREYA_TYPE_VOID, name->span);
        if (function.body.count == 1) {
            FreyaStmt *stmt =
                *(FreyaStmt **)freya_vec_get(&function.body, 0);
            stmt->kind = FREYA_STMT_EXPR;
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->functions,
                   FreyaFunction, function);
}

