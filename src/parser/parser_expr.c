#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Postfix, unary, and binary expressions: precedence
   climbing over primary expressions. */

/* In concise files a spaced '(' or '[' starts a juxtaposition
   argument, so postfix call/index must be adjacent: f(x) and
   xs[0] are call/index, f (x) and xs [0] are application. */
static int concise_postfix_adjacent(const Parser *parser) {
    const FreyaToken *previous;
    if (!parser->concise || parser->pos == 0) {
        return 1;
    }
    previous = &parser->tokens[parser->pos - 1];
    return peek(parser)->span.offset ==
           previous->span.offset + previous->span.length;
}

FreyaExpr *freya_parser_parse_postfix(Parser *parser) {
    FreyaExpr *expr = freya_parser_parse_primary(parser);
    size_t chain = 0;
    for (;;) {
        /* The final iteration finds no postfix and returns, so
           the bound is chain length plus that last look. */
        if (++chain > FREYA_MAX_EXPR_CHAIN + 1) {
            freya_parser_error_at(parser, peek(parser)->span,
                                  FREYA_DIAG_PARSE_TOO_DEEP,
                                  "expression is nested too deeply");
            return expr;
        }
        /* Once the depth limit has fired, do not let postfix calls
           or indexing recurse further during error recovery: each
           remaining '(' would otherwise nest another
           freya_parser_parse_call_args chain and overflow the stack on hostile
           input such as thousands of open parentheses. */
        if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
            return expr;
        }
        if (check(parser, FREYA_TOK_LT) &&
            (expr->kind == FREYA_EXPR_NAME ||
             (expr->kind == FREYA_EXPR_FIELD &&
              expr->left->kind == FREYA_EXPR_NAME))) {
            FreyaVec type_args;
            if (freya_parser_try_parse_type_args(parser, &type_args)) {
                const char *callee = expr->text;
                const char *alias = expr->kind == FREYA_EXPR_FIELD
                                        ? expr->left->text
                                        : NULL;
                FreyaSpan span = expr->span;
                if (check(parser, FREYA_TOK_COLONCOLON)) {
                    expr = freya_parser_parse_enum_variant_tail(parser, callee, alias,
                                                   type_args, span);
                } else if (check(parser, FREYA_TOK_LBRACE)) {
                    int is_collection =
                        alias == NULL &&
                        (strcmp(callee, "Map") == 0 ||
                         strcmp(callee, "Set") == 0);
                    FreyaExpr *literal = freya_parser_new_expr(
                        parser,
                        is_collection
                            ? FREYA_EXPR_COLLECTION_LITERAL
                            : FREYA_EXPR_STRUCT_LITERAL,
                        span);
                    literal->text = callee;
                    literal->module_alias = alias;
                    literal->type_args = type_args;
                    expr = is_collection
                               ? freya_parser_parse_collection_literal_body(parser,
                                                               literal)
                               : freya_parser_parse_struct_literal_body(parser,
                                                           literal);
                } else if (!check(parser, FREYA_TOK_LPAREN)) {
                    FreyaExpr *reference =
                        freya_parser_new_expr(parser, FREYA_EXPR_FUNCTION_REF, span);
                    reference->text = callee;
                    reference->module_alias = alias;
                    reference->type_args = type_args;
                    expr = reference;
                } else if (expr->kind == FREYA_EXPR_FIELD) {
                    FreyaExpr *call =
                        freya_parser_new_expr(parser, FREYA_EXPR_METHOD_CALL, span);
                    call->left = expr->left;
                    call->text = callee;
                    call->type_args = type_args;
                    freya_parser_parse_call_args(parser, call);
                    expr = call;
                } else {
                    FreyaExpr *call =
                        freya_parser_new_expr(parser, FREYA_EXPR_CALL, span);
                    FreyaExpr *name_expr =
                        freya_parser_new_expr(parser, FREYA_EXPR_NAME, span);
                    name_expr->text = callee;
                    call->left = name_expr;
                    call->module_alias = alias;
                    call->type_args = type_args;
                    freya_parser_parse_call_args(parser, call);
                    expr = call;
                }
                continue;
            }
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            expr->kind == FREYA_EXPR_FIELD && expr->text != NULL &&
            expr->left->kind == FREYA_EXPR_NAME) {
            FreyaExpr *literal =
                freya_parser_new_expr(parser, FREYA_EXPR_STRUCT_LITERAL, expr->span);
            freya_parser_error_module_dot(parser, expr->span,
                                          expr->left->text,
                                          expr->text);
            literal->text = expr->text;
            literal->module_alias = expr->left->text;
            expr = freya_parser_parse_struct_literal_body(parser, literal);
            continue;
        }
        if (check(parser, FREYA_TOK_LPAREN) &&
            concise_postfix_adjacent(parser)) {
            FreyaSpan span = peek(parser)->span;
            FreyaExpr *call = freya_parser_new_expr(parser, FREYA_EXPR_CALL, expr->span);
            (void)span;
            if (expr->kind == FREYA_EXPR_FIELD && expr->text != NULL) {
                call->kind = FREYA_EXPR_METHOD_CALL;
                call->text = expr->text;
                call->left = expr->left;
            } else {
                call->left = expr;
            }
            freya_parser_parse_call_args(parser, call);
            expr = call;
            continue;
        }
        if (check(parser, FREYA_TOK_LBRACKET) &&
            concise_postfix_adjacent(parser)) {
            FreyaExpr *index;
            advance(parser);
            skip_newlines(parser);
            if (match(parser, FREYA_TOK_DOTDOT)) {
                index = freya_parser_new_expr(parser, FREYA_EXPR_SLICE, expr->span);
                index->left = expr;
                skip_newlines(parser);
                if (!check(parser, FREYA_TOK_RBRACKET)) {
                    parser->depth++;
                    index->right = freya_parser_parse_conditional_no_range(parser);
                    parser->depth--;
                    index->has_end = 1;
                }
            } else {
                FreyaExpr *first;
                parser->depth++;
                first = freya_parser_parse_conditional_no_range(parser);
                parser->depth--;
                skip_newlines(parser);
                if (match(parser, FREYA_TOK_DOTDOT)) {
                    index = freya_parser_new_expr(parser, FREYA_EXPR_SLICE, expr->span);
                    index->left = expr;
                    FREYA_VEC_PUSH(parser->arena, &index->args,
                                   FreyaExpr *, first);
                    index->has_start = 1;
                    skip_newlines(parser);
                    if (!check(parser, FREYA_TOK_RBRACKET)) {
                        parser->depth++;
                        index->right = freya_parser_parse_conditional_no_range(parser);
                        parser->depth--;
                        index->has_end = 1;
                    }
                } else {
                    index = freya_parser_new_expr(parser, FREYA_EXPR_INDEX, expr->span);
                    index->left = expr;
                    index->right = first;
                }
            }
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RBRACKET, "']' after index");
            expr = index;
            continue;
        }
        if (check(parser, FREYA_TOK_QUESTION) && parser->pos > 0 &&
            peek(parser)->span.offset ==
                parser->tokens[parser->pos - 1].span.offset +
                    parser->tokens[parser->pos - 1].span.length) {
            /* Postfix ? propagates None/Err. It must be adjacent to
               the operand (f()?), which keeps the conditional
               operator (cond ? a : b, with whitespace before ?)
               unambiguous. */
            FreyaSpan span = advance(parser)->span;
            FreyaExpr *try_expr = freya_parser_new_expr(parser, FREYA_EXPR_TRY, span);
            try_expr->left = expr;
            expr = try_expr;
            continue;
        }
        if (check(parser, FREYA_TOK_NEWLINE)) {
            size_t ahead = 0;
            while (peek_at(parser, ahead)->kind == FREYA_TOK_NEWLINE) {
                ahead++;
            }
            if (peek_at(parser, ahead)->kind == FREYA_TOK_DOT) {
                skip_newlines(parser);
            }
        }
        if (check(parser, FREYA_TOK_DOT)) {
            const FreyaToken *field;
            FreyaExpr *access;
            advance(parser);
            access = freya_parser_new_expr(parser, FREYA_EXPR_FIELD, expr->span);
            access->left = expr;
            if (check(parser, FREYA_TOK_INT)) {
                /* Tuple index .0; text stays NULL, index in
                   variant_index. */
                field = advance(parser);
                if (field->int_value < 0) {
                    freya_parser_error_at(parser, field->span,
                        FREYA_DIAG_PARSE_UNEXPECTED,
                             "tuple index must not be negative");
                }
                access->variant_index = (size_t)field->int_value;
            } else {
                field = freya_parser_expect(parser, FREYA_TOK_IDENT,
                               "a field name or tuple index after '.'");
                access->text = field->text;
            }
            expr = access;
            continue;
        }
        break;
    }
    return expr;
}

FreyaExpr *freya_parser_parse_unary(Parser *parser);

/* Postfix with optional exponent. Exponent binds tighter than a
   leading unary sign, so -2 ** 2 is -(2 ** 2), and it is
   right-associative: 2 ** 3 ** 2 is 2 ** (3 ** 2). The exponent
   itself may carry a sign: 2 ** -2. */
static FreyaExpr *parse_power(Parser *parser) {
    FreyaExpr *expr = freya_parser_parse_postfix(parser);
    if (check(parser, FREYA_TOK_STARSTAR)) {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *binary = freya_parser_new_expr(parser, FREYA_EXPR_BINARY, span);
        skip_newlines(parser);
        binary->op = FREYA_OP_POW;
        binary->left = expr;
        parser->depth++;
        binary->right = freya_parser_parse_unary(parser);
        parser->depth--;
        return binary;
    }
    return expr;
}

FreyaExpr *freya_parser_parse_unary(Parser *parser) {
    /* Entry check, before any recursive descent: prefix chains
       (not not ..., - - ..., await await ..., unsafe unsafe ...)
       and right-associative power chains recurse through here
       once per operator and reach a primary only at the very
       end, so the primary leaf check alone lets tens of
       thousands of frames accumulate first. Returning a dummy
       without consuming unwinds the bounded frames; recovery
       then synchronizes on the remaining operators, and the
       binary loop's chain bound caps the spine if it resumes
       consuming them as infix operators (+ and - chains). */
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_TOO_DEEP,
                              "expression is nested too deeply");
        return freya_parser_new_expr(parser, FREYA_EXPR_INT,
                                     peek(parser)->span);
    }
    if (check(parser, FREYA_TOK_AWAIT) ||
        check(parser, FREYA_TOK_UNSAFE)) {
        /* await binds like a unary operator: await f() + 1 is
           (await f()) + 1, and await (a + b) awaits the sum.
           unsafe marks the FFI boundary at the call site:
           unsafe labs(-5). */
        const FreyaToken *token = advance(parser);
        FreyaExpr *expr = freya_parser_new_expr(
            parser,
            token->kind == FREYA_TOK_AWAIT ? FREYA_EXPR_AWAIT
                                           : FREYA_EXPR_UNSAFE,
            token->span);
        parser->depth++;
        expr->left = freya_parser_parse_unary(parser);
        parser->depth--;
        return expr;
    }
    /* Fold -literal so the minimum values -9223372036854775808 and
       -2147483648i32 are literals, not negations of an out-of-range
       positive literal. Exponent and method-call postfix keep the
       general path: -2 ** 2 is -(2 ** 2). */
    if (check(parser, FREYA_TOK_MINUS) &&
        (peek_at(parser, 1)->kind == FREYA_TOK_INT ||
         peek_at(parser, 1)->kind == FREYA_TOK_FLOAT) &&
        peek_at(parser, 2)->kind != FREYA_TOK_STARSTAR &&
        peek_at(parser, 2)->kind != FREYA_TOK_DOT &&
        peek_at(parser, 1)->literal_kind != FREYA_TYPE_U32 &&
        peek_at(parser, 1)->literal_kind != FREYA_TYPE_U64) {
        const FreyaToken *sign = advance(parser);
        const FreyaToken *literal = advance(parser);
        FreyaExpr *expr = freya_parser_new_expr(
            parser,
            literal->kind == FREYA_TOK_INT ? FREYA_EXPR_INT
                                           : FREYA_EXPR_FLOAT,
            sign->span);
        expr->literal_kind = literal->literal_kind;
        expr->uint_value = literal->uint_value;
        expr->int_value = literal->int_value == INT64_MIN
                              ? INT64_MIN
                              : -literal->int_value;
        expr->float_value = -literal->float_value;
        return expr;
    }
    if (check(parser, FREYA_TOK_MINUS) || check(parser, FREYA_TOK_PLUS) ||
        check(parser, FREYA_TOK_TILDE) || check(parser, FREYA_TOK_NOT)) {
        const FreyaToken *token = advance(parser);
        FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_UNARY, token->span);
        expr->op = token->kind == FREYA_TOK_MINUS   ? FREYA_OP_NEG
                   : token->kind == FREYA_TOK_PLUS  ? FREYA_OP_POS
                   : token->kind == FREYA_TOK_TILDE ? FREYA_OP_BIT_NOT
                                                    : FREYA_OP_NOT;
        parser->depth++;
        expr->left = token->kind == FREYA_TOK_NOT
                         ? freya_parser_parse_unary(parser)
                         : (check(parser, FREYA_TOK_MINUS) ||
                                    check(parser, FREYA_TOK_PLUS) ||
                                    check(parser, FREYA_TOK_TILDE)
                                ? freya_parser_parse_unary(parser)
                                : parse_power(parser));
        parser->depth--;
        return expr;
    }
    return parse_power(parser);
}

typedef struct {
    FreyaTokenKind token;
    FreyaOp op;
    int precedence;
} BinaryOp;

/* Loosest to tightest: or, and, equality, comparison/membership,
   range, bitwise or, bitwise xor, bitwise and, shift, additive,
   multiplicative. Exponent and unary are handled above; ternary is
   looser than all of these. Range binds tighter than membership so
   3 in 1..4 and r == 2..5 group the range first. */
static const BinaryOp BINARY_OPS[] = {
    {FREYA_TOK_OR, FREYA_OP_OR, 1},     {FREYA_TOK_AND, FREYA_OP_AND, 2},
    {FREYA_TOK_EQ, FREYA_OP_EQ, 3},     {FREYA_TOK_NE, FREYA_OP_NE, 3},
    {FREYA_TOK_LT, FREYA_OP_LT, 4},     {FREYA_TOK_LE, FREYA_OP_LE, 4},
    {FREYA_TOK_GT, FREYA_OP_GT, 4},     {FREYA_TOK_GE, FREYA_OP_GE, 4},
    {FREYA_TOK_IN, FREYA_OP_IN, 4},
    {FREYA_TOK_PIPE, FREYA_OP_BIT_OR, 6},
    {FREYA_TOK_CARET, FREYA_OP_BIT_XOR, 7},
    {FREYA_TOK_AMP, FREYA_OP_BIT_AND, 8},
    {FREYA_TOK_SHL, FREYA_OP_SHL, 9},   {FREYA_TOK_SHR, FREYA_OP_SHR, 9},
    {FREYA_TOK_PLUS, FREYA_OP_ADD, 10}, {FREYA_TOK_MINUS, FREYA_OP_SUB, 10},
    {FREYA_TOK_STAR, FREYA_OP_MUL, 11}, {FREYA_TOK_SLASH, FREYA_OP_DIV, 11},
    {FREYA_TOK_PERCENT, FREYA_OP_MOD, 11},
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

static int concise_atom_start(const Parser *parser) {
    const FreyaToken *token = peek(parser);
    const FreyaToken *previous;
    if (parser->pos == 0) {
        return 0;
    }
    previous = &parser->tokens[parser->pos - 1];
    if (token->span.line != previous->span.line) {
        return 0;
    }
    switch (token->kind) {
    case FREYA_TOK_IDENT:
    case FREYA_TOK_INT:
    case FREYA_TOK_FLOAT:
    case FREYA_TOK_STRING:
    case FREYA_TOK_CHAR:
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
    case FREYA_TOK_LBRACKET:
    case FREYA_TOK_LPAREN:
    case FREYA_TOK_BACKSLASH:
        return 1;
    default:
        return 0;
    }
}

/* Juxtaposition application binds tighter than every binary
   operator: f x + g y is (f x) + (g y). Arguments are atoms;
   a compound argument is parenthesized or piped. */
static FreyaExpr *parse_application(Parser *parser) {
    FreyaExpr *callee = freya_parser_parse_unary(parser);
    FreyaVec args;
    if (parser->no_application || !concise_atom_start(parser)) {
        return callee;
    }
    freya_vec_init(&args, sizeof(FreyaExpr *));
    while (concise_atom_start(parser)) {
        FreyaExpr *arg;
        parser->depth++;
        arg = freya_parser_parse_postfix(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &args, FreyaExpr *, arg);
    }
    return freya_parser_concise_apply(parser, callee, &args);
}

FreyaExpr *freya_parser_parse_binary(Parser *parser, int min_precedence) {
    FreyaExpr *left = parser->concise
                          ? parse_application(parser)
                          : freya_parser_parse_unary(parser);
    size_t chain = 0;
    for (;;) {
        const BinaryOp *op = find_binary_op(peek(parser)->kind);
        if (parser->concise && check(parser, FREYA_TOK_SHR)) {
            op = NULL; /* >> is composition in concise mode */
        }
        if (parser->no_pipe && check(parser, FREYA_TOK_PIPE)) {
            op = NULL; /* comprehension separator */
        }
        if (parser->no_in && check(parser, FREYA_TOK_IN)) {
            op = NULL; /* var-in separator */
        }
        FreyaOp actual_op;
        int precedence;
        FreyaSpan span;
        FreyaExpr *right;
        FreyaExpr *binary;
        if (op == NULL && !parser->no_range &&
            (check(parser, FREYA_TOK_DOTDOT) ||
             check(parser, FREYA_TOK_DOTDOTEQ))) {
            int inclusive = check(parser, FREYA_TOK_DOTDOTEQ);
            FreyaExpr *range;
            if (5 < min_precedence) {
                break;
            }
            span = advance(parser)->span;
            skip_newlines(parser);
            parser->depth++;
            right = freya_parser_parse_binary(parser, 6);
            parser->depth--;
            if (++chain > FREYA_MAX_EXPR_CHAIN) {
                freya_parser_error_at(parser, span,
                                      FREYA_DIAG_PARSE_TOO_DEEP,
                                      "expression is nested too deeply");
                continue;
            }
            range = freya_parser_new_expr(parser, FREYA_EXPR_RANGE, span);
            range->inclusive = inclusive;
            range->left = left;
            range->right = right;
            left = range;
            continue;
        }
        if (op == NULL && check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "div") == 0) {
            /* Floor division is the contextual infix keyword
               div (as in Nim): // is the line comment, so the
               Python spelling cannot survive. div remains an
               ordinary identifier outside infix position. */
            actual_op = FREYA_OP_FLOOR_DIV;
            precedence = 11;
            if (precedence < min_precedence) {
                break;
            }
            span = advance(parser)->span;
        } else if (op == NULL && check(parser, FREYA_TOK_NOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IN) {
            actual_op = FREYA_OP_NOT_IN;
            precedence = 4;
            if (precedence < min_precedence) {
                break;
            }
            span = advance(parser)->span; /* not */
            advance(parser);              /* in */
        } else {
            if (op == NULL || op->precedence < min_precedence) {
                break;
            }
            actual_op = op->op;
            precedence = op->precedence;
            span = advance(parser)->span;
        }
        skip_newlines(parser); /* continuation after an operator */
        parser->depth++;
        right = freya_parser_parse_binary(parser, precedence + 1);
        parser->depth--;
        if (++chain > FREYA_MAX_EXPR_CHAIN) {
            /* Keep consuming operands so recovery stays in sync,
               but stop growing the left spine: the diagnostic
               already fails the parse, and a bounded AST keeps
               later walks (LSP analysis) off the stack edge. */
            freya_parser_error_at(parser, span,
                                  FREYA_DIAG_PARSE_TOO_DEEP,
                                  "expression is nested too deeply");
            continue;
        }
        binary = freya_parser_new_expr(parser, FREYA_EXPR_BINARY, span);
        binary->op = actual_op;
        binary->left = left;
        binary->right = right;
        left = binary;
    }
    return left;
}

static FreyaExpr *parse_range(Parser *parser) {
    return freya_parser_parse_binary(parser, 1);
}

FreyaExpr *freya_parser_parse_conditional_no_range(Parser *parser) {
    FreyaExpr *left;
    parser->no_range++;
    left = freya_parser_parse_binary(parser, 1);
    parser->no_range--;
    if (match(parser, FREYA_TOK_QUESTION)) {
        FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_TERNARY, left->span);
        expr->left = left;
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_conditional_no_range(parser));
        parser->depth--;
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' in the conditional expression");
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_conditional_no_range(parser));
        parser->depth--;
        return expr;
    }
    return left;
}

FreyaExpr *freya_parser_parse_expr(Parser *parser) {
    FreyaExpr *left = parse_range(parser);
    if (parser->concise) {
        while (check(parser, FREYA_TOK_PIPE_GT) ||
               check(parser, FREYA_TOK_SHR) ||
               check(parser, FREYA_TOK_DOLLAR)) {
            FreyaTokenKind kind = advance(parser)->kind;
            FreyaExpr *right;
            skip_newlines(parser);
            parser->depth++;
            right = kind == FREYA_TOK_DOLLAR
                        ? freya_parser_parse_expr(parser)
                        : parse_range(parser);
            parser->depth--;
            if (kind == FREYA_TOK_SHR) {
                left = freya_parser_concise_compose(parser, left,
                                                    right);
            } else {
                FreyaVec args;
                freya_vec_init(&args, sizeof(FreyaExpr *));
                if (kind == FREYA_TOK_PIPE_GT) {
                    FREYA_VEC_PUSH(parser->arena, &args,
                                   FreyaExpr *, left);
                    left = freya_parser_concise_apply(parser, right,
                                                      &args);
                } else {
                    FREYA_VEC_PUSH(parser->arena, &args,
                                   FreyaExpr *, right);
                    left = freya_parser_concise_apply(parser, left,
                                                      &args);
                }
            }
            if (kind == FREYA_TOK_DOLLAR) {
                break;
            }
        }
    }
    if (match(parser, FREYA_TOK_QUESTION)) {
        FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_TERNARY, left->span);
        expr->left = left;
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_expr(parser));
        parser->depth--;
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' in the conditional expression");
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       freya_parser_parse_expr(parser));
        parser->depth--;
        return expr;
    }
    return left;
}


