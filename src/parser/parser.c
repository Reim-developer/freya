#include "parser/parser.h"

#include <string.h>

#define FREYA_MAX_EXPR_DEPTH 256

typedef struct {
    FreyaArena *arena;
    const FreyaToken *tokens;
    size_t count;
    size_t pos;
    FreyaDiagList *diags;
    int failed;
    int depth;
} Parser;

static const FreyaToken *peek(const Parser *parser) {
    return &parser->tokens[parser->pos];
}

static const FreyaToken *advance(Parser *parser) {
    const FreyaToken *token = &parser->tokens[parser->pos];
    if (parser->pos + 1 < parser->count) {
        parser->pos++;
    }
    return token;
}

static int check(const Parser *parser, FreyaTokenKind kind) {
    return peek(parser)->kind == kind;
}

static int match(Parser *parser, FreyaTokenKind kind) {
    if (check(parser, kind)) {
        advance(parser);
        return 1;
    }
    return 0;
}

static void error_at(Parser *parser, FreyaSpan span, const char *message) {
    if (!parser->failed) {
        freya_diag_add(parser->arena, parser->diags, span, "%s", message);
    }
    parser->failed = 1;
}

static const FreyaToken *expect(Parser *parser, FreyaTokenKind kind,
                                const char *what) {
    if (check(parser, kind)) {
        return advance(parser);
    }
    if (!parser->failed) {
        freya_diag_add(parser->arena, parser->diags, peek(parser)->span,
                       "expected %s, found %s", what,
                       freya_token_kind_name(peek(parser)->kind));
    }
    parser->failed = 1;
    return peek(parser);
}

static void skip_newlines(Parser *parser) {
    while (check(parser, FREYA_TOK_NEWLINE)) {
        advance(parser);
    }
}

static FreyaExpr *new_expr(Parser *parser, FreyaExprKind kind,
                           FreyaSpan span) {
    FreyaExpr *expr = (FreyaExpr *)freya_arena_alloc(parser->arena, sizeof *expr);
    expr->kind = kind;
    expr->span = span;
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    return expr;
}

static FreyaStmt *new_stmt(Parser *parser, FreyaStmtKind kind,
                           FreyaSpan span) {
    FreyaStmt *stmt = (FreyaStmt *)freya_arena_alloc(parser->arena, sizeof *stmt);
    stmt->kind = kind;
    stmt->span = span;
    freya_vec_init(&stmt->branches, sizeof(FreyaBranch));
    freya_vec_init(&stmt->body, sizeof(FreyaStmt *));
    return stmt;
}

static FreyaType *new_type(Parser *parser, FreyaTypeKind kind,
                           FreyaSpan span) {
    FreyaType *type = (FreyaType *)freya_arena_alloc(parser->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    return type;
}

typedef struct {
    const char *name;
    FreyaTypeKind kind;
} BuiltinType;

static const BuiltinType BUILTIN_TYPES[] = {
    {"void", FREYA_TYPE_VOID},     {"int", FREYA_TYPE_INT},
    {"float", FREYA_TYPE_FLOAT},   {"bool", FREYA_TYPE_BOOL},
    {"string", FREYA_TYPE_STRING},
};

static FreyaType *parse_type(Parser *parser) {
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "a type name");
    FreyaType *type = NULL;
    size_t i;
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        error_at(parser, name->span, "type is nested too deeply");
        return new_type(parser, FREYA_TYPE_ERROR, name->span);
    }
    if (check(parser, FREYA_TOK_DOT)) {
        const FreyaToken *member;
        advance(parser);
        member = expect(parser, FREYA_TOK_IDENT,
                        "a type name after the module qualifier");
        type = new_type(parser, FREYA_TYPE_STRUCT, name->span);
        type->module_alias = name->text;
        type->struct_name = member->text;
    } else if (!check(parser, FREYA_TOK_LT)) {
        for (i = 0; i < sizeof BUILTIN_TYPES / sizeof BUILTIN_TYPES[0];
             i++) {
            if (name->text != NULL &&
                strcmp(name->text, BUILTIN_TYPES[i].name) == 0) {
                type = new_type(parser, BUILTIN_TYPES[i].kind, name->span);
                break;
            }
        }
        if (type == NULL) {
            type = new_type(parser, FREYA_TYPE_STRUCT, name->span);
            type->struct_name = name->text;
        }
    } else {
        type = new_type(parser, FREYA_TYPE_STRUCT, name->span);
        type->struct_name = name->text;
    }
    if (check(parser, FREYA_TOK_LT)) {
        advance(parser);
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            parser->depth++;
            arg = parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *,
                           arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
        skip_newlines(parser);
        expect(parser, FREYA_TOK_GT, "'>' after type arguments");
    }
    while (check(parser, FREYA_TOK_LBRACKET)) {
        FreyaSpan span = advance(parser)->span;
        FreyaType *array;
        expect(parser, FREYA_TOK_RBRACKET, "']' after '[' in array type");
        array = new_type(parser, FREYA_TYPE_ARRAY, span);
        array->elem = type;
        type = array;
    }
    return type;
}

/* Speculatively parses <type, ...> at the current '<'. Commits only
   when a call or struct literal follows, so that a < b > c remains a
   comparison. On failure the parser state is restored. */
static int try_parse_type_args(Parser *parser, FreyaVec *out) {
    size_t saved_pos = parser->pos;
    size_t saved_diags = parser->diags->items.count;
    int saved_failed = parser->failed;
    FreyaVec args;
    freya_vec_init(&args, sizeof(FreyaType *));
    advance(parser); /* < */
    skip_newlines(parser);
    for (;;) {
        FreyaType *arg;
        parser->depth++;
        arg = parse_type(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &args, FreyaType *, arg);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    if (!match(parser, FREYA_TOK_GT) ||
        (!check(parser, FREYA_TOK_LPAREN) &&
         !check(parser, FREYA_TOK_LBRACE))) {
        parser->pos = saved_pos;
        parser->diags->items.count = saved_diags;
        parser->failed = saved_failed;
        return 0;
    }
    *out = args;
    return 1;
}

static void parse_type_params(Parser *parser, FreyaVec *out) {
    freya_vec_init(out, sizeof(FreyaTypeParam));
    if (!match(parser, FREYA_TOK_LT)) {
        return;
    }
    skip_newlines(parser);
    for (;;) {
        const FreyaToken *name =
            expect(parser, FREYA_TOK_IDENT, "a type parameter name");
        FreyaTypeParam param;
        param.name = name->text;
        param.span = name->span;
        FREYA_VEC_PUSH(parser->arena, out, FreyaTypeParam, param);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_GT, "'>' after type parameters");
}


static FreyaExpr *parse_expr(Parser *parser);

/* Parses { field: value, ... } into a struct literal expression whose
   text/module_alias/type_args are already set. */
static FreyaExpr *parse_struct_literal_body(Parser *parser,
                                            FreyaExpr *expr) {
    advance(parser); /* { */
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RBRACE)) {
        for (;;) {
            const FreyaToken *field =
                expect(parser, FREYA_TOK_IDENT, "a field name");
            FreyaFieldInit init;
            expect(parser, FREYA_TOK_COLON, "':' after field name");
            skip_newlines(parser);
            parser->depth++;
            init.value = parse_expr(parser);
            parser->depth--;
            init.name = field->text;
            init.span = field->span;
            FREYA_VEC_PUSH(parser->arena, &expr->fields, FreyaFieldInit,
                           init);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RBRACE)) {
                break;
            }
        }
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RBRACE, "'}'");
    return expr;
}

static FreyaExpr *parse_primary(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaExpr *expr;
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        error_at(parser, token->span, "expression is nested too deeply");
        return new_expr(parser, FREYA_EXPR_INT, token->span);
    }
    switch (token->kind) {
    case FREYA_TOK_INT:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_INT, token->span);
        expr->int_value = token->int_value;
        return expr;
    case FREYA_TOK_FLOAT:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_FLOAT, token->span);
        expr->float_value = token->float_value;
        return expr;
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_BOOL, token->span);
        expr->bool_value = token->kind == FREYA_TOK_TRUE;
        return expr;
    case FREYA_TOK_STRING:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_STRING, token->span);
        expr->text = token->text;
        expr->text_length = token->text_length;
        return expr;
    case FREYA_TOK_LPAREN:
        advance(parser);
        skip_newlines(parser);
        parser->depth++;
        expr = parse_expr(parser);
        parser->depth--;
        skip_newlines(parser);
        expect(parser, FREYA_TOK_RPAREN, "')'");
        return expr;
    case FREYA_TOK_LBRACKET: {
        FreyaSpan span = advance(parser)->span;
        expr = new_expr(parser, FREYA_EXPR_ARRAY_LITERAL, span);
        skip_newlines(parser);
        if (!check(parser, FREYA_TOK_RBRACKET)) {
            for (;;) {
                FreyaExpr *element;
                parser->depth++;
                element = parse_expr(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                               element);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
                if (check(parser, FREYA_TOK_RBRACKET)) {
                    break;
                }
            }
        }
        skip_newlines(parser);
        expect(parser, FREYA_TOK_RBRACKET, "']'");
        return expr;
    }
    case FREYA_TOK_IDENT: {
        advance(parser);
        if (check(parser, FREYA_TOK_LBRACE)) {
            expr = new_expr(parser, FREYA_EXPR_STRUCT_LITERAL, token->span);
            expr->text = token->text;
            return parse_struct_literal_body(parser, expr);
        }
        expr = new_expr(parser, FREYA_EXPR_NAME, token->span);
        expr->text = token->text;
        return expr;
    }
    default:
        if (!parser->failed) {
            freya_diag_add(parser->arena, parser->diags, token->span,
                           "expected an expression, found %s",
                           freya_token_kind_name(token->kind));
        }
        parser->failed = 1;
        if (!check(parser, FREYA_TOK_EOF) &&
            !check(parser, FREYA_TOK_NEWLINE)) {
            advance(parser);
        }
        return new_expr(parser, FREYA_EXPR_INT, token->span);
    }
}

static FreyaExpr *parse_postfix(Parser *parser) {
    FreyaExpr *expr = parse_primary(parser);
    for (;;) {
        if (check(parser, FREYA_TOK_LT) &&
            (expr->kind == FREYA_EXPR_NAME ||
             (expr->kind == FREYA_EXPR_FIELD &&
              expr->left->kind == FREYA_EXPR_NAME))) {
            FreyaVec type_args;
            if (try_parse_type_args(parser, &type_args)) {
                const char *callee = expr->text;
                const char *alias = expr->kind == FREYA_EXPR_FIELD
                                        ? expr->left->text
                                        : NULL;
                FreyaSpan span = expr->span;
                if (check(parser, FREYA_TOK_LBRACE)) {
                    FreyaExpr *literal = new_expr(
                        parser, FREYA_EXPR_STRUCT_LITERAL, span);
                    literal->text = callee;
                    literal->module_alias = alias;
                    literal->type_args = type_args;
                    expr = parse_struct_literal_body(parser, literal);
                } else {
                    FreyaExpr *call =
                        new_expr(parser, FREYA_EXPR_CALL, span);
                    FreyaExpr *name_expr =
                        new_expr(parser, FREYA_EXPR_NAME, span);
                    name_expr->text = callee;
                    call->left = name_expr;
                    call->module_alias = alias;
                    call->type_args = type_args;
                    advance(parser); /* ( */
                    skip_newlines(parser);
                    if (!check(parser, FREYA_TOK_RPAREN)) {
                        for (;;) {
                            FreyaExpr *arg;
                            parser->depth++;
                            arg = parse_expr(parser);
                            parser->depth--;
                            FREYA_VEC_PUSH(parser->arena, &call->args,
                                           FreyaExpr *, arg);
                            skip_newlines(parser);
                            if (!match(parser, FREYA_TOK_COMMA)) {
                                break;
                            }
                            skip_newlines(parser);
                        }
                    }
                    skip_newlines(parser);
                    expect(parser, FREYA_TOK_RPAREN,
                           "')' after arguments");
                    expr = call;
                }
                continue;
            }
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            expr->kind == FREYA_EXPR_FIELD &&
            expr->left->kind == FREYA_EXPR_NAME) {
            FreyaExpr *literal =
                new_expr(parser, FREYA_EXPR_STRUCT_LITERAL, expr->span);
            literal->text = expr->text;
            literal->module_alias = expr->left->text;
            expr = parse_struct_literal_body(parser, literal);
            continue;
        }
        if (check(parser, FREYA_TOK_LPAREN)) {
            FreyaSpan span = peek(parser)->span;
            FreyaExpr *call = new_expr(parser, FREYA_EXPR_CALL, expr->span);
            (void)span;
            if (expr->kind == FREYA_EXPR_FIELD &&
                expr->left->kind == FREYA_EXPR_NAME) {
                FreyaExpr *name_expr =
                    new_expr(parser, FREYA_EXPR_NAME, expr->span);
                name_expr->text = expr->text;
                call->module_alias = expr->left->text;
                call->left = name_expr;
            } else {
                call->left = expr;
            }
            advance(parser);
            skip_newlines(parser);
            if (!check(parser, FREYA_TOK_RPAREN)) {
                for (;;) {
                    FreyaExpr *arg;
                    parser->depth++;
                    arg = parse_expr(parser);
                    parser->depth--;
                    FREYA_VEC_PUSH(parser->arena, &call->args, FreyaExpr *,
                                   arg);
                    skip_newlines(parser);
                    if (!match(parser, FREYA_TOK_COMMA)) {
                        break;
                    }
                    skip_newlines(parser);
                }
            }
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RPAREN, "')' after arguments");
            expr = call;
            continue;
        }
        if (check(parser, FREYA_TOK_LBRACKET)) {
            FreyaExpr *index = new_expr(parser, FREYA_EXPR_INDEX, expr->span);
            index->left = expr;
            advance(parser);
            skip_newlines(parser);
            parser->depth++;
            index->right = parse_expr(parser);
            parser->depth--;
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RBRACKET, "']' after index");
            expr = index;
            continue;
        }
        if (check(parser, FREYA_TOK_DOT)) {
            const FreyaToken *field;
            FreyaExpr *access;
            advance(parser);
            field = expect(parser, FREYA_TOK_IDENT, "a field name after '.'");
            access = new_expr(parser, FREYA_EXPR_FIELD, expr->span);
            access->left = expr;
            access->text = field->text;
            expr = access;
            continue;
        }
        break;
    }
    return expr;
}

static FreyaExpr *parse_unary(Parser *parser) {
    if (check(parser, FREYA_TOK_MINUS) || check(parser, FREYA_TOK_NOT)) {
        const FreyaToken *token = advance(parser);
        FreyaExpr *expr = new_expr(parser, FREYA_EXPR_UNARY, token->span);
        expr->op = token->kind == FREYA_TOK_MINUS ? FREYA_OP_NEG
                                                  : FREYA_OP_NOT;
        parser->depth++;
        expr->left = parse_unary(parser);
        parser->depth--;
        return expr;
    }
    return parse_postfix(parser);
}

typedef struct {
    FreyaTokenKind token;
    FreyaOp op;
    int precedence;
} BinaryOp;

static const BinaryOp BINARY_OPS[] = {
    {FREYA_TOK_OR, FREYA_OP_OR, 1},     {FREYA_TOK_AND, FREYA_OP_AND, 2},
    {FREYA_TOK_EQ, FREYA_OP_EQ, 3},     {FREYA_TOK_NE, FREYA_OP_NE, 3},
    {FREYA_TOK_LT, FREYA_OP_LT, 4},     {FREYA_TOK_LE, FREYA_OP_LE, 4},
    {FREYA_TOK_GT, FREYA_OP_GT, 4},     {FREYA_TOK_GE, FREYA_OP_GE, 4},
    {FREYA_TOK_PLUS, FREYA_OP_ADD, 5},  {FREYA_TOK_MINUS, FREYA_OP_SUB, 5},
    {FREYA_TOK_STAR, FREYA_OP_MUL, 6},  {FREYA_TOK_SLASH, FREYA_OP_DIV, 6},
    {FREYA_TOK_PERCENT, FREYA_OP_MOD, 6},
};

static const BinaryOp *find_binary_op(FreyaTokenKind kind) {
    size_t i;
    for (i = 0; i < sizeof BINARY_OPS / sizeof BINARY_OPS[0]; i++) {
        if (BINARY_OPS[i].token == kind) {
            return &BINARY_OPS[i];
        }
    }
    return NULL;
}

static FreyaExpr *parse_binary(Parser *parser, int min_precedence) {
    FreyaExpr *left = parse_unary(parser);
    for (;;) {
        const BinaryOp *op = find_binary_op(peek(parser)->kind);
        FreyaSpan span;
        FreyaExpr *right;
        FreyaExpr *binary;
        if (op == NULL || op->precedence < min_precedence) {
            break;
        }
        span = advance(parser)->span;
        skip_newlines(parser); /* continuation after an operator */
        parser->depth++;
        right = parse_binary(parser, op->precedence + 1);
        parser->depth--;
        binary = new_expr(parser, FREYA_EXPR_BINARY, span);
        binary->op = op->op;
        binary->left = left;
        binary->right = right;
        left = binary;
    }
    return left;
}

static FreyaExpr *parse_expr(Parser *parser) {
    return parse_binary(parser, 1);
}

static void parse_block(Parser *parser, FreyaVec *body);
static FreyaStmt *parse_stmt(Parser *parser);

static void expect_statement_end(Parser *parser) {
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
        return;
    }
    if (check(parser, FREYA_TOK_END) || check(parser, FREYA_TOK_ELIF) ||
        check(parser, FREYA_TOK_ELSE) || check(parser, FREYA_TOK_EOF)) {
        return;
    }
    if (!parser->failed) {
        freya_diag_add(parser->arena, parser->diags, peek(parser)->span,
                       "expected a newline after the statement, found %s",
                       freya_token_kind_name(peek(parser)->kind));
    }
    parser->failed = 1;
}

static FreyaStmt *parse_if(Parser *parser) {
    FreyaSpan span = advance(parser)->span; /* if */
    FreyaStmt *stmt = new_stmt(parser, FREYA_STMT_IF, span);
    for (;;) {
        FreyaBranch branch;
        freya_vec_init(&branch.body, sizeof(FreyaStmt *));
        branch.condition = parse_expr(parser);
        expect(parser, FREYA_TOK_COLON, "':' after the condition");
        parse_block(parser, &branch.body);
        FREYA_VEC_PUSH(parser->arena, &stmt->branches, FreyaBranch, branch);
        if (match(parser, FREYA_TOK_ELIF)) {
            continue;
        }
        break;
    }
    if (match(parser, FREYA_TOK_ELSE)) {
        FreyaBranch branch;
        freya_vec_init(&branch.body, sizeof(FreyaStmt *));
        branch.condition = NULL;
        expect(parser, FREYA_TOK_COLON, "':' after else");
        parse_block(parser, &branch.body);
        FREYA_VEC_PUSH(parser->arena, &stmt->branches, FreyaBranch, branch);
    }
    expect(parser, FREYA_TOK_END, "'end' to close the if statement");
    expect_statement_end(parser);
    return stmt;
}

static FreyaStmt *parse_stmt(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaStmt *stmt;
    switch (token->kind) {
    case FREYA_TOK_LET:
    case FREYA_TOK_VAR: {
        const FreyaToken *name;
        advance(parser);
        stmt = new_stmt(parser,
                        token->kind == FREYA_TOK_LET ? FREYA_STMT_LET
                                                     : FREYA_STMT_VAR,
                        token->span);
        name = expect(parser, FREYA_TOK_IDENT, "a variable name");
        stmt->name = name->text;
        expect(parser, FREYA_TOK_COLON, "':' after the variable name");
        stmt->declared = parse_type(parser);
        expect(parser, FREYA_TOK_ASSIGN, "'=' before the initializer");
        skip_newlines(parser);
        stmt->expr = parse_expr(parser);
        expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_IF:
        return parse_if(parser);
    case FREYA_TOK_WHILE:
        advance(parser);
        stmt = new_stmt(parser, FREYA_STMT_WHILE, token->span);
        stmt->expr = parse_expr(parser);
        expect(parser, FREYA_TOK_COLON, "':' after the condition");
        parse_block(parser, &stmt->body);
        expect(parser, FREYA_TOK_END, "'end' to close the while loop");
        expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_FOR: {
        const FreyaToken *name;
        advance(parser);
        stmt = new_stmt(parser, FREYA_STMT_FOR, token->span);
        name = expect(parser, FREYA_TOK_IDENT, "a loop variable name");
        stmt->name = name->text;
        expect(parser, FREYA_TOK_COLON, "':' after the loop variable");
        stmt->declared = parse_type(parser);
        expect(parser, FREYA_TOK_IN, "'in' after the loop variable type");
        stmt->expr = parse_expr(parser);
        expect(parser, FREYA_TOK_DOTDOT, "'..' between the range bounds");
        skip_newlines(parser);
        stmt->range_end = parse_expr(parser);
        expect(parser, FREYA_TOK_COLON, "':' after the range");
        parse_block(parser, &stmt->body);
        expect(parser, FREYA_TOK_END, "'end' to close the for loop");
        expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_BREAK:
        advance(parser);
        stmt = new_stmt(parser, FREYA_STMT_BREAK, token->span);
        expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_CONTINUE:
        advance(parser);
        stmt = new_stmt(parser, FREYA_STMT_CONTINUE, token->span);
        expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_RETURN:
        advance(parser);
        stmt = new_stmt(parser, FREYA_STMT_RETURN, token->span);
        if (!check(parser, FREYA_TOK_NEWLINE) &&
            !check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
            stmt->expr = parse_expr(parser);
        }
        expect_statement_end(parser);
        return stmt;
    default: {
        FreyaExpr *expr = parse_expr(parser);
        if (match(parser, FREYA_TOK_ASSIGN)) {
            stmt = new_stmt(parser, FREYA_STMT_ASSIGN, expr->span);
            if (expr->kind != FREYA_EXPR_NAME &&
                expr->kind != FREYA_EXPR_FIELD &&
                expr->kind != FREYA_EXPR_INDEX) {
                error_at(parser, expr->span,
                         "the left side of an assignment must be a "
                         "variable, field, or element");
            }
            stmt->target = expr;
            skip_newlines(parser);
            stmt->expr = parse_expr(parser);
            expect_statement_end(parser);
            return stmt;
        }
        stmt = new_stmt(parser, FREYA_STMT_EXPR, expr->span);
        stmt->expr = expr;
        expect_statement_end(parser);
        return stmt;
    }
    }
}

static void parse_block(Parser *parser, FreyaVec *body) {
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_ELIF) &&
           !check(parser, FREYA_TOK_ELSE) && !check(parser, FREYA_TOK_EOF)) {
        FreyaStmt *stmt = parse_stmt(parser);
        FREYA_VEC_PUSH(parser->arena, body, FreyaStmt *, stmt);
        if (parser->failed) {
            /* Synchronize to the next line so parsing always terminates. */
            while (!check(parser, FREYA_TOK_NEWLINE) &&
                   !check(parser, FREYA_TOK_EOF)) {
                advance(parser);
            }
            skip_newlines(parser);
            return;
        }
        skip_newlines(parser);
    }
}

static void parse_function(Parser *parser, FreyaProgram *program,
                           int is_pub) {
    FreyaSpan span = advance(parser)->span; /* function */
    const FreyaToken *name =
        expect(parser, FREYA_TOK_IDENT, "a function name");
    FreyaFunction function;
    memset(&function, 0, sizeof function);
    function.name = name->text;
    function.span = span;
    function.is_pub = is_pub;
    parse_type_params(parser, &function.type_params);
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    expect(parser, FREYA_TOK_LPAREN, "'(' after the function name");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            const FreyaToken *param_name =
                expect(parser, FREYA_TOK_IDENT, "a parameter name");
            FreyaParam param;
            expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            param.type = parse_type(parser);
            FREYA_VEC_PUSH(parser->arena, &function.params, FreyaParam,
                           param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RPAREN, "')' after the parameters");
    expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
    function.return_type = parse_type(parser);
    expect(parser, FREYA_TOK_COLON, "':' after the return type");
    parse_block(parser, &function.body);
    expect(parser, FREYA_TOK_END, "'end' to close the function");
    FREYA_VEC_PUSH(parser->arena, &program->functions, FreyaFunction,
                   function);
}

static void parse_struct(Parser *parser, FreyaProgram *program,
                         int is_pub) {
    FreyaSpan span = advance(parser)->span; /* struct */
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "a struct name");
    FreyaStructDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    expect(parser, FREYA_TOK_COLON, "':' after the struct name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *field_name =
            expect(parser, FREYA_TOK_IDENT, "a field name");
        FreyaStructField field;
        expect(parser, FREYA_TOK_COLON, "':' after the field name");
        field.name = field_name->text;
        field.span = field_name->span;
        field.type = parse_type(parser);
        FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField, field);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the field declaration");
            break;
        }
        if (parser->failed) {
            break;
        }
    }
    expect(parser, FREYA_TOK_END, "'end' to close the struct declaration");
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
}

static void parse_import(Parser *parser, FreyaProgram *program) {
    FreyaSpan span = advance(parser)->span; /* import */
    const FreyaToken *path =
        expect(parser, FREYA_TOK_STRING, "an import path string");
    const FreyaToken *alias;
    FreyaImport import;
    expect(parser, FREYA_TOK_AS, "'as' after the import path");
    alias = expect(parser, FREYA_TOK_IDENT, "a module alias");
    import.path = path->text;
    import.alias = alias->text;
    import.span = span;
    FREYA_VEC_PUSH(parser->arena, &program->imports, FreyaImport, import);
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        expect(parser, FREYA_TOK_NEWLINE,
               "a newline after the import declaration");
    }
}

FreyaParseResult freya_parse(FreyaArena *arena, const FreyaLexResult *lexed,
                             FreyaDiagList *diags) {
    Parser parser;
    FreyaParseResult result;
    parser.arena = arena;
    parser.tokens = (const FreyaToken *)lexed->tokens.items;
    parser.count = lexed->tokens.count;
    parser.pos = 0;
    parser.diags = diags;
    parser.failed = 0;
    parser.depth = 0;
    freya_vec_init(&result.program.imports, sizeof(FreyaImport));
    freya_vec_init(&result.program.functions, sizeof(FreyaFunction));
    freya_vec_init(&result.program.structs, sizeof(FreyaStructDecl));
    skip_newlines(&parser);
    while (!check(&parser, FREYA_TOK_EOF)) {
        int is_pub = match(&parser, FREYA_TOK_PUB);
        if (check(&parser, FREYA_TOK_FUNCTION)) {
            parse_function(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_STRUCT)) {
            parse_struct(&parser, &result.program, is_pub);
        } else if (!is_pub && check(&parser, FREYA_TOK_IMPORT)) {
            parse_import(&parser, &result.program);
        } else {
            if (!parser.failed) {
                freya_diag_add(
                    arena, diags, peek(&parser)->span,
                    "expected an import, function, or struct declaration, "
                    "found %s",
                    freya_token_kind_name(peek(&parser)->kind));
            }
            parser.failed = 1;
            advance(&parser);
        }
        if (parser.failed) {
            break;
        }
        skip_newlines(&parser);
    }
    return result;
}

int freya_type_equal(const FreyaType *a, const FreyaType *b) {
    size_t i;
    if (a->kind != b->kind) {
        return 0;
    }
    if (a->kind == FREYA_TYPE_ARRAY) {
        return freya_type_equal(a->elem, b->elem);
    }
    if (a->kind == FREYA_TYPE_PARAM) {
        return a->struct_name != NULL && b->struct_name != NULL &&
               strcmp(a->struct_name, b->struct_name) == 0;
    }
    if (a->kind == FREYA_TYPE_STRUCT) {
        if (a->struct_name == NULL || b->struct_name == NULL ||
            strcmp(a->struct_name, b->struct_name) != 0 ||
            a->type_args.count != b->type_args.count) {
            return 0;
        }
        if ((a->module_alias == NULL) != (b->module_alias == NULL)) {
            return 0;
        }
        if (a->module_alias != NULL &&
            strcmp(a->module_alias, b->module_alias) != 0) {
            return 0;
        }
        for (i = 0; i < a->type_args.count; i++) {
            if (!freya_type_equal(
                    *(FreyaType *const *)freya_vec_get(&a->type_args, i),
                    *(FreyaType *const *)freya_vec_get(&b->type_args, i))) {
                return 0;
            }
        }
        return 1;
    }
    return 1;
}

char *freya_type_name(const FreyaType *type, char *buffer, size_t size) {
    switch (type->kind) {
    case FREYA_TYPE_VOID: snprintf(buffer, size, "void"); break;
    case FREYA_TYPE_INT: snprintf(buffer, size, "int"); break;
    case FREYA_TYPE_FLOAT: snprintf(buffer, size, "float"); break;
    case FREYA_TYPE_BOOL: snprintf(buffer, size, "bool"); break;
    case FREYA_TYPE_STRING: snprintf(buffer, size, "string"); break;
    case FREYA_TYPE_PARAM:
        snprintf(buffer, size, "%s",
                 type->struct_name == NULL ? "?" : type->struct_name);
        break;
    case FREYA_TYPE_STRUCT: {
        size_t used;
        size_t i;
        if (type->module_alias != NULL) {
            snprintf(buffer, size, "%s.%s", type->module_alias,
                     type->struct_name == NULL ? "?" : type->struct_name);
        } else {
            snprintf(buffer, size, "%s",
                     type->struct_name == NULL ? "?" : type->struct_name);
        }
        if (type->type_args.count > 0) {
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, "<");
            }
            for (i = 0; i < type->type_args.count; i++) {
                char inner[128];
                freya_type_name(
                    *(FreyaType *const *)freya_vec_get(&type->type_args, i),
                    inner, sizeof inner);
                used = strlen(buffer);
                if (used + 1 < size) {
                    snprintf(buffer + used, size - used, "%s%s",
                             i == 0 ? "" : ", ", inner);
                }
            }
            used = strlen(buffer);
            if (used + 1 < size) {
                snprintf(buffer + used, size - used, ">");
            }
        }
        break;
    }
    case FREYA_TYPE_ARRAY: {
        char inner[128];
        freya_type_name(type->elem, inner, sizeof inner);
        snprintf(buffer, size, "%s[]", inner);
        break;
    }
    case FREYA_TYPE_ERROR:
    default: snprintf(buffer, size, "<error>"); break;
    }
    return buffer;
}
