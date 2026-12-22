#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Syntax diagnostics per parse run. Past the cap the parser
   keeps recovering silently so it always terminates, and
   synchronization reports the cap once. */
#define FREYA_PARSER_MAX_ERRORS 32

int freya_parser_report_error(Parser *parser) {
    parser->failed = 1;
    if (parser->suppress ||
        parser->error_count >= FREYA_PARSER_MAX_ERRORS) {
        parser->suppress = 1;
        return 0;
    }
    parser->suppress = 1;
    parser->error_count++;
    return 1;
}

void freya_parser_error_at(Parser *parser, FreyaSpan span, const char *message) {
    if (freya_parser_report_error(parser)) {
        freya_diag_add_ex(parser->arena, parser->diags, span, message,
                          NULL, "%s", message);
    }
}

void freya_parser_error_module_dot(Parser *parser, FreyaSpan span,
                                   const char *alias,
                                   const char *name) {
    char help[192];
    if (parser->error_count >= FREYA_PARSER_MAX_ERRORS) {
        return;
    }
    parser->failed = 1;
    parser->error_count++;
    snprintf(help, sizeof help, "write '%s::%s'", alias, name);
    freya_diag_add_ex(parser->arena, parser->diags, span,
                      "module access uses '::'", help,
                      "module access uses '::', not '.': "
                      "'%s.%s' is not valid",
                      alias, name);
}

const FreyaToken *freya_parser_expect(Parser *parser, FreyaTokenKind kind,
                                const char *what) {
    if (check(parser, kind)) {
        return advance(parser);
    }
    if (freya_parser_report_error(parser)) {
        char label[160];
        snprintf(label, sizeof label, "expected %s", what);
        freya_diag_add_ex(parser->arena, parser->diags,
                          peek(parser)->span, label, NULL,
                          "expected %s, found %s", what,
                          freya_token_kind_name(peek(parser)->kind));
    }
    return peek(parser);
}

static void parser_note_error_cap(Parser *parser) {
    if (parser->error_count >= FREYA_PARSER_MAX_ERRORS &&
        !parser->cap_reported) {
        parser->cap_reported = 1;
        freya_diag_add_ex(
            parser->arena, parser->diags, peek(parser)->span,
            "further syntax errors are suppressed", NULL,
            "too many syntax errors; further errors are "
            "suppressed");
    }
}

/* Member loops (struct, enum, trait, impl, class) have no
   else/elif of their own: synchronize_line stopping at one
   would loop forever on the same token, so member recovery
   consumes it and resynchronizes at the next line. */
void freya_parser_synchronize_member(Parser *parser) {
    freya_parser_synchronize_line(parser);
    if (check(parser, FREYA_TOK_ELSE) ||
        check(parser, FREYA_TOK_ELIF)) {
        advance(parser);
        parser->suppress = 1;
        freya_parser_synchronize_line(parser);
    }
}

void freya_parser_synchronize_line(Parser *parser) {
    parser_note_error_cap(parser);
    while (!check(parser, FREYA_TOK_NEWLINE) &&
           !check(parser, FREYA_TOK_END) &&
           !check(parser, FREYA_TOK_ELIF) &&
           !check(parser, FREYA_TOK_ELSE) &&
           !check(parser, FREYA_TOK_EOF)) {
        advance(parser);
    }
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    }
    parser->pending_gt = 0;
    if (!check(parser, FREYA_TOK_EOF)) {
        parser->suppress = 0;
    }
}

/* Whether the current token can start a top-level item, the
   synchronization target after a failed declaration. A
   declaration keyword inside a failed body is not a valid
   statement starter, so stopping there loses nothing that
   would have parsed. */
static int at_item_starter(Parser *parser) {
    switch (peek(parser)->kind) {
    case FREYA_TOK_PUB:
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_IMPL:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_TYPE:
    case FREYA_TOK_CONST:
    case FREYA_TOK_IMPORT:
    case FREYA_TOK_USE:
    case FREYA_TOK_GENERATOR:
    case FREYA_TOK_ASYNC:
    case FREYA_TOK_UNSAFE:
    case FREYA_TOK_EOF:
        return 1;
    case FREYA_TOK_IDENT: {
        const char *text = peek(parser)->text;
        if (text != NULL &&
            (strcmp(text, "class") == 0 ||
             strcmp(text, "macro_rules") == 0 ||
             strcmp(text, "template") == 0 ||
             strcmp(text, "macro") == 0 ||
             strcmp(text, "comptime") == 0 ||
             strcmp(text, "test") == 0 ||
             strcmp(text, "setup") == 0 ||
             strcmp(text, "teardown") == 0)) {
            return 1;
        }
        return freya_parser_at_macro_invocation(parser);
    }
    default:
        return 0;
    }
}

void freya_parser_synchronize_item(Parser *parser) {
    parser_note_error_cap(parser);
    while (!at_item_starter(parser)) {
        advance(parser);
    }
    parser->pending_gt = 0;
    if (!check(parser, FREYA_TOK_EOF)) {
        parser->suppress = 0;
    }
}

/* Consumes a '>' closing type arguments. A '>>' token closing two
   nested generic types is split: the first call consumes the token
   and records the second '>', the next call consumes the record. */
int freya_parser_expect_gt(Parser *parser) {
    if (parser->pending_gt) {
        parser->pending_gt = 0;
        return 1;
    }
    if (check(parser, FREYA_TOK_GT)) {
        advance(parser);
        return 1;
    }
    if (check(parser, FREYA_TOK_SHR)) {
        advance(parser);
        parser->pending_gt = 1;
        return 1;
    }
    freya_parser_expect(parser, FREYA_TOK_GT, "'>' after type arguments");
    return 0;
}

FreyaExpr *freya_parser_new_expr(Parser *parser, FreyaExprKind kind,
                           FreyaSpan span) {
    FreyaExpr *expr = (FreyaExpr *)freya_arena_alloc(parser->arena, sizeof *expr);
    expr->kind = kind;
    expr->span = span;
    freya_vec_init(&expr->args, sizeof(FreyaExpr *));
    freya_vec_init(&expr->fields, sizeof(FreyaFieldInit));
    freya_vec_init(&expr->type_args, sizeof(FreyaType *));
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dyn_vtable, sizeof(FreyaDynVtableEntry));
    expr->core_method = -1;
    expr->variant_index = (size_t)-1;
    return expr;
}

FreyaStmt *freya_parser_new_stmt(Parser *parser, FreyaStmtKind kind,
                           FreyaSpan span) {
    FreyaStmt *stmt = (FreyaStmt *)freya_arena_alloc(parser->arena, sizeof *stmt);
    stmt->kind = kind;
    stmt->span = span;
    freya_vec_init(&stmt->branches, sizeof(FreyaBranch));
    freya_vec_init(&stmt->body, sizeof(FreyaStmt *));
    freya_vec_init(&stmt->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&stmt->type_args, sizeof(FreyaType *));
    freya_vec_init(&stmt->bindings, sizeof(FreyaBinding));
    return stmt;
}

FreyaType *freya_parser_new_type(Parser *parser, FreyaTypeKind kind,
                           FreyaSpan span) {
    FreyaType *type = (FreyaType *)freya_arena_alloc(parser->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}


void freya_parser_expect_statement_end(Parser *parser) {
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
        return;
    }
    if (check(parser, FREYA_TOK_END) || check(parser, FREYA_TOK_ELIF) ||
        check(parser, FREYA_TOK_ELSE) || check(parser, FREYA_TOK_EOF)) {
        return;
    }
    if (freya_parser_report_error(parser)) {
        freya_diag_add_ex(parser->arena, parser->diags,
                          peek(parser)->span,
                          "expected a newline after the statement",
                          NULL,
                          "expected a newline after the statement, "
                          "found %s",
                          freya_token_kind_name(peek(parser)->kind));
    }
}

static FreyaStmt *parse_if(Parser *parser) {
    FreyaSpan span = advance(parser)->span; /* if */
    FreyaStmt *stmt = freya_parser_new_stmt(parser, FREYA_STMT_IF, span);
    for (;;) {
        FreyaBranch branch;
        freya_vec_init(&branch.body, sizeof(FreyaStmt *));
        branch.condition = freya_parser_parse_expr(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the condition");
        freya_parser_parse_block(parser, &branch.body);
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
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after else");
        freya_parser_parse_block(parser, &branch.body);
        FREYA_VEC_PUSH(parser->arena, &stmt->branches, FreyaBranch, branch);
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the if statement");
    freya_parser_expect_statement_end(parser);
    return stmt;
}


static int compound_op(FreyaTokenKind kind, FreyaOp *op_out) {
    switch (kind) {
    case FREYA_TOK_PLUS_ASSIGN: *op_out = FREYA_OP_ADD; return 1;
    case FREYA_TOK_MINUS_ASSIGN: *op_out = FREYA_OP_SUB; return 1;
    case FREYA_TOK_STAR_ASSIGN: *op_out = FREYA_OP_MUL; return 1;
    case FREYA_TOK_SLASH_ASSIGN: *op_out = FREYA_OP_DIV; return 1;
    case FREYA_TOK_PERCENT_ASSIGN: *op_out = FREYA_OP_MOD; return 1;
    case FREYA_TOK_AMP_ASSIGN: *op_out = FREYA_OP_BIT_AND; return 1;
    case FREYA_TOK_PIPE_ASSIGN: *op_out = FREYA_OP_BIT_OR; return 1;
    case FREYA_TOK_CARET_ASSIGN: *op_out = FREYA_OP_BIT_XOR; return 1;
    case FREYA_TOK_SHL_ASSIGN: *op_out = FREYA_OP_SHL; return 1;
    case FREYA_TOK_SHR_ASSIGN: *op_out = FREYA_OP_SHR; return 1;
    case FREYA_TOK_POW_ASSIGN: *op_out = FREYA_OP_POW; return 1;
    default: return 0;
    }
}

static void check_assign_target(Parser *parser, FreyaExpr *expr) {
    if (expr->kind != FREYA_EXPR_NAME && expr->kind != FREYA_EXPR_FIELD &&
        expr->kind != FREYA_EXPR_INDEX) {
        freya_parser_error_at(parser, expr->span,
                 "the left side of an assignment must be a "
                 "variable, field, or element");
    }
}

static FreyaStmt *make_compound(Parser *parser, FreyaExpr *target,
                                FreyaOp op, FreyaExpr *value,
                                FreyaSpan span) {
    FreyaStmt *stmt = freya_parser_new_stmt(parser, FREYA_STMT_ASSIGN, span);
    check_assign_target(parser, target);
    stmt->target = target;
    stmt->expr = value;
    stmt->op = op;
    stmt->is_compound = 1;
    return stmt;
}

static FreyaExpr *int_literal(Parser *parser, int64_t value,
                              FreyaSpan span) {
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_INT, span);
    expr->int_value = value;
    return expr;
}


/* Wraps a cleanup expression in a synthesized void lambda so
   defer and using capture locals exactly like a written
   lambda, and the checker and compiler need no second
   capture mechanism. The expression result is discarded. */
static FreyaExpr *make_cleanup_lambda(Parser *parser,
                                      FreyaExpr *cleanup,
                                      FreyaSpan span) {
    FreyaExpr *expr =
        freya_parser_new_expr(parser, FREYA_EXPR_LAMBDA, span);
    FreyaFunction *function = (FreyaFunction *)freya_arena_alloc(
        parser->arena, sizeof *function);
    FreyaStmt *body =
        freya_parser_new_stmt(parser, FREYA_STMT_EXPR, span);
    memset(function, 0, sizeof *function);
    function->name = "<defer>";
    function->span = span;
    function->is_lambda = 1;
    function->has_body = 1;
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    function->return_type =
        freya_parser_new_type(parser, FREYA_TYPE_VOID, span);
    body->expr = cleanup;
    FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *, body);
    expr->lambda = function;
    return expr;
}

FreyaStmt *freya_parser_parse_stmt(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaStmt *stmt;
    if (freya_parser_at_macro_invocation(parser)) {
        return freya_parser_parse_macro_call_stmt(parser);
    }
    switch (token->kind) {
    case FREYA_TOK_LET:
    case FREYA_TOK_VAR: {
        const FreyaToken *name;
        advance(parser);
        stmt = freya_parser_new_stmt(parser,
                        token->kind == FREYA_TOK_LET ? FREYA_STMT_LET
                                                     : FREYA_STMT_VAR,
                        token->span);
        if (match(parser, FREYA_TOK_LPAREN)) {
            /* Destructuring: let (a: int, _: string) = tuple */
            skip_newlines(parser);
            for (;;) {
                const FreyaToken *binding_name =
                    freya_parser_expect(parser, FREYA_TOK_IDENT,
                           "a binding name or '_' in destructuring");
                FreyaBinding binding;
                memset(&binding, 0, sizeof binding);
                binding.span = binding_name->span;
                if (binding_name->text != NULL &&
                    strcmp(binding_name->text, "_") != 0) {
                    binding.name = binding_name->text;
                    if (parser->concise &&
                        (check(parser, FREYA_TOK_COMMA) ||
                         check(parser, FREYA_TOK_RPAREN))) {
                        binding.type = NULL; /* inferred */
                    } else {
                        freya_parser_expect(parser, FREYA_TOK_COLON,
                               "':' after the binding name");
                        binding.type = freya_parser_parse_type(parser);
                    }
                }
                FREYA_VEC_PUSH(parser->arena, &stmt->bindings,
                               FreyaBinding, binding);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
                if (check(parser, FREYA_TOK_RPAREN)) break;
            }
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RPAREN,
                   "')' after destructuring bindings");
            freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' before the initializer");
            skip_newlines(parser);
            stmt->expr = freya_parser_parse_expr(parser);
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a variable name");
        stmt->name = name->text;
        if (parser->concise && check(parser, FREYA_TOK_ASSIGN)) {
            stmt->declared = NULL; /* inferred from initializer */
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the variable name");
            stmt->declared = freya_parser_parse_type(parser);
        }
        freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' before the initializer");
        skip_newlines(parser);
        stmt->expr = freya_parser_parse_expr(parser);
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_IF:
        return parse_if(parser);
    case FREYA_TOK_WHILE:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_WHILE, token->span);
        stmt->expr = freya_parser_parse_expr(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the condition");
        freya_parser_parse_block(parser, &stmt->body);
        freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the while loop");
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_FOR: {
        const FreyaToken *name;
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_FOR, token->span);
        name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a loop variable name");
        stmt->name = name->text;
        if (parser->concise && check(parser, FREYA_TOK_IN)) {
            advance(parser); /* in */
            stmt->declared = NULL; /* inferred from the iterable */
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the loop variable");
            stmt->declared = freya_parser_parse_type(parser);
            freya_parser_expect(parser, FREYA_TOK_IN, "'in' after the loop variable type");
        }
        stmt->expr = freya_parser_parse_expr(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the iterable");
        freya_parser_parse_block(parser, &stmt->body);
        freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the for loop");
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_BREAK:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_BREAK, token->span);
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_CONTINUE:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_CONTINUE, token->span);
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_YIELD:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_YIELD, token->span);
        stmt->expr = freya_parser_parse_expr(parser);
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_DEFER:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_DEFER,
                                     token->span);
        stmt->expr = make_cleanup_lambda(
            parser, freya_parser_parse_expr(parser), token->span);
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_USING: {
        const FreyaToken *name;
        FreyaExpr *receiver;
        FreyaExpr *close_call;
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_USING,
                                     token->span);
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                                   "a resource name after 'using'");
        stmt->name = name->text;
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' after the resource name");
        stmt->declared = freya_parser_parse_type(parser);
        freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                            "'=' before the resource initializer");
        skip_newlines(parser);
        stmt->expr = freya_parser_parse_expr(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON,
                            "':' after the resource initializer");
        receiver = freya_parser_new_expr(parser, FREYA_EXPR_NAME,
                                         token->span);
        receiver->text = stmt->name;
        close_call = freya_parser_new_expr(
            parser, FREYA_EXPR_METHOD_CALL, token->span);
        close_call->left = receiver;
        close_call->text = "close";
        stmt->target =
            make_cleanup_lambda(parser, close_call, token->span);
        freya_parser_parse_block(parser, &stmt->body);
        freya_parser_expect(parser, FREYA_TOK_END,
                            "'end' to close the using block");
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_RETURN:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN, token->span);
        if (!check(parser, FREYA_TOK_NEWLINE) &&
            !check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
            stmt->expr = freya_parser_parse_expr(parser);
        }
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_MATCH: {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *scrutinee;
        parser->no_struct_literal++;
        scrutinee = freya_parser_parse_binary(parser, 1);
        parser->no_struct_literal--;
        if (match(parser, FREYA_TOK_COLON)) {
            stmt = freya_parser_new_stmt(parser, FREYA_STMT_MATCH, span);
            stmt->expr = scrutinee;
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_END) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaMatchArm arm = freya_parser_parse_match_arm(parser, 0);
                FREYA_VEC_PUSH(parser->arena, &stmt->arms, FreyaMatchArm,
                               arm);
                if (parser->suppress) {
                    freya_parser_synchronize_line(parser);
                    continue;
                }
                skip_newlines(parser);
            }
            freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the match");
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        /* Expression form used as a statement. */
        {
            FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_MATCH, span);
            expr->left = scrutinee;
            freya_parser_expect(parser, FREYA_TOK_LBRACE,
                   "'{' or ':' after the match value");
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RBRACE) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaMatchArm arm = freya_parser_parse_match_arm(parser, 1);
                FREYA_VEC_PUSH(parser->arena, &expr->arms, FreyaMatchArm,
                               arm);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            freya_parser_expect(parser, FREYA_TOK_RBRACE,
                   "'}' to close the match expression");
            stmt = freya_parser_new_stmt(parser, FREYA_STMT_EXPR, span);
            stmt->expr = expr;
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
    }
    case FREYA_TOK_PLUSPLUS:
    case FREYA_TOK_MINUSMINUS: {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *target = freya_parser_parse_postfix(parser);
        stmt = make_compound(
            parser, target,
            token->kind == FREYA_TOK_PLUSPLUS ? FREYA_OP_ADD : FREYA_OP_SUB,
            int_literal(parser, 1, span), span);
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    default: {
        FreyaExpr *expr = freya_parser_parse_expr(parser);
        FreyaOp compound;
        if (compound_op(peek(parser)->kind, &compound)) {
            FreyaSpan span = advance(parser)->span;
            skip_newlines(parser);
            stmt = make_compound(parser, expr, compound,
                                 freya_parser_parse_expr(parser), span);
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        if (check(parser, FREYA_TOK_PLUSPLUS) ||
            check(parser, FREYA_TOK_MINUSMINUS)) {
            FreyaTokenKind kind = peek(parser)->kind;
            FreyaSpan span = advance(parser)->span;
            stmt = make_compound(
                parser, expr,
                kind == FREYA_TOK_PLUSPLUS ? FREYA_OP_ADD : FREYA_OP_SUB,
                int_literal(parser, 1, span), span);
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        if (match(parser, FREYA_TOK_ASSIGN)) {
            stmt = freya_parser_new_stmt(parser, FREYA_STMT_ASSIGN, expr->span);
            if (expr->kind != FREYA_EXPR_NAME &&
                expr->kind != FREYA_EXPR_FIELD &&
                expr->kind != FREYA_EXPR_INDEX) {
                freya_parser_error_at(parser, expr->span,
                         "the left side of an assignment must be a "
                         "variable, field, or element");
            }
            stmt->target = expr;
            skip_newlines(parser);
            stmt->expr = freya_parser_parse_expr(parser);
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_EXPR, expr->span);
        stmt->expr = expr;
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    }
}

void freya_parser_parse_block(Parser *parser, FreyaVec *body) {
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_ELIF) &&
           !check(parser, FREYA_TOK_ELSE) && !check(parser, FREYA_TOK_EOF)) {
        FreyaStmt *stmt = freya_parser_parse_stmt(parser);
        FREYA_VEC_PUSH(parser->arena, body, FreyaStmt *, stmt);
        if (parser->suppress) {
            /* Unrecovered error in this statement: synchronize
               to the next line and keep parsing the block, so
               later statements report their own errors. An
               error a nested block already recovered from has
               suppress clear and does not resynchronize here. */
            freya_parser_synchronize_line(parser);
            continue;
        }
        skip_newlines(parser);
    }
}

static void parse_params_variadic(Parser *parser, FreyaVec *params,
                                  int *extern_variadic);

/* Parses '(' parameter, ... ')' into params, which the caller
   initializes. Shared by functions, class constructors, and
   property setters. */
static void parse_params(Parser *parser, FreyaVec *params) {
    parse_params_variadic(parser, params, NULL);
}

/* Parameter list; when extern_variadic is non-NULL, a trailing
   ... parameter is the C variadic marker and sets it. */
static void parse_params_variadic(Parser *parser, FreyaVec *params,
                                  int *extern_variadic) {
    freya_parser_expect(parser, FREYA_TOK_LPAREN, "'(' after the parameter list opener");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            if (extern_variadic != NULL &&
                check(parser, FREYA_TOK_ELLIPSIS)) {
                advance(parser);
                *extern_variadic = 1;
                skip_newlines(parser);
                break;
            }
            const FreyaToken *param_name;
            FreyaParam param;
            memset(&param, 0, sizeof param);
            param.is_var = match(parser, FREYA_TOK_VAR);
            param_name =
                freya_parser_expect(parser, FREYA_TOK_IDENT, "a parameter name");
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            param.type = freya_parser_parse_type(parser);
            if (match(parser, FREYA_TOK_ELLIPSIS)) {
                param.is_variadic = 1;
            }
            if (match(parser, FREYA_TOK_ASSIGN)) {
                skip_newlines(parser);
                parser->depth++;
                param.default_value = freya_parser_parse_expr(parser);
                parser->depth--;
            }
            FREYA_VEC_PUSH(parser->arena, params, FreyaParam,
                           param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    freya_parser_expect(parser, FREYA_TOK_RPAREN, "')' after the parameters");
}

static void parse_function_into(Parser *parser, FreyaVec *out,
                                int is_pub, int allow_signature_only,
                                int is_generator, int is_async,
                                int is_unsafe) {
    FreyaSpan span = advance(parser)->span; /* function */
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a function name");
    FreyaFunction function;
    memset(&function, 0, sizeof function);
    function.name = name->text;
    function.span = span;
    function.is_pub = is_pub;
    function.is_generator = is_generator;
    function.is_async = is_async;
    function.is_unsafe = is_unsafe;
    function.has_body = 1;
    freya_parser_parse_type_params(parser, &function.type_params);
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.captures, sizeof(FreyaCapture));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    parse_params(parser, &function.params);
    freya_parser_expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
    function.return_type = freya_parser_parse_type(parser);
    if (allow_signature_only && !check(parser, FREYA_TOK_COLON)) {
        /* Trait method signature without a default body. */
        function.has_body = 0;
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the return type");
        freya_parser_parse_block(parser, &function.body);
        freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the function");
    }
    FREYA_VEC_PUSH(parser->arena, out, FreyaFunction, function);
}

/* One method declaration: an optional async prefix, then a
   function. An async method returns Future<T> like an async
   function; self is captured by value at the call, so the
   future may outlive the receiver expression and mutations
   of self inside the body do not write back to the caller. */
static int parse_method_into(Parser *parser, FreyaVec *out,
                             int is_pub, int allow_signature_only) {
    int is_async = match(parser, FREYA_TOK_ASYNC);
    if (!check(parser, FREYA_TOK_FUNCTION)) {
        return 0;
    }
    parse_function_into(parser, out, is_pub, allow_signature_only,
                        0, is_async, 0);
    return 1;
}

/* The two bodyless function declarations share one signature
   shape. unsafe extern function name(params) -> type from
   "library" symbol "c_name" is the named unsafe boundary: the
   signature is trusted, never verified against the C library,
   and every call site must be written inside an unsafe
   expression; the library is loaded lazily at the first call.
   host function name(params) -> type is the safe host
   boundary: the host program supplies the implementation by
   registering a callback under the declared name, values cross
   as checked embedding trees, and calls need no unsafe. host
   is contextual, like class and repr, so it stays an ordinary
   identifier everywhere else. */
static void parse_bodyless_function(Parser *parser,
                                    FreyaProgram *program,
                                    int is_pub, int is_host) {
    FreyaSpan span = advance(parser)->span; /* unsafe or host */
    const FreyaToken *name;
    FreyaFunction function;
    if (is_host) {
        freya_parser_expect(parser, FREYA_TOK_FUNCTION,
               "'function' after 'host'");
    } else {
        freya_parser_expect(parser, FREYA_TOK_EXTERN,
                            "'extern' after 'unsafe'");
        freya_parser_expect(parser, FREYA_TOK_FUNCTION,
               "'function' after 'unsafe extern'");
    }
    name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                               "a function name");
    memset(&function, 0, sizeof function);
    function.name = name->text;
    function.span = span;
    function.is_pub = is_pub;
    function.is_extern = !is_host;
    function.is_host = is_host;
    if (is_host) {
        function.host_name = name->text;
        /* Assigned by the checker, after every synthesized
           host declaration, so a source declaration never
           selects a callback registered for another name. */
        function.host_index = (size_t)-1;
    }
    function.has_body = 0;
    freya_vec_init(&function.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.captures, sizeof(FreyaCapture));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    if (is_host) {
        /* Parsed so the checker can name the restriction: a
           host signature is one concrete callback signature. */
        freya_parser_parse_type_params(parser,
                                       &function.type_params);
        parse_params(parser, &function.params);
    } else {
        parse_params_variadic(parser, &function.params,
                              &function.is_extern_variadic);
    }
    freya_parser_expect(parser, FREYA_TOK_ARROW,
                        "'->' before the return type");
    function.return_type = freya_parser_parse_type(parser);
    if (!is_host) {
        const FreyaToken *library;
        const FreyaToken *symbol;
        if (!(check(parser, FREYA_TOK_IDENT) &&
              strcmp(peek(parser)->text, "from") == 0)) {
            freya_parser_error_at(parser, peek(parser)->span,
                     "expected 'from' and a library name after "
                     "the extern return type, as in from \"c\" "
                     "symbol \"labs\"");
        } else {
            advance(parser);
        }
        library = freya_parser_expect(
            parser, FREYA_TOK_STRING,
            "a library name string after 'from'");
        function.extern_library = library->text;
        if (!(check(parser, FREYA_TOK_IDENT) &&
              strcmp(peek(parser)->text, "symbol") == 0)) {
            freya_parser_error_at(parser, peek(parser)->span,
                     "expected 'symbol' and a C symbol name "
                     "after the extern library");
        } else {
            advance(parser);
        }
        symbol = freya_parser_expect(
            parser, FREYA_TOK_STRING,
            "a C symbol name string after 'symbol'");
        function.extern_symbol = symbol->text;
    }
    FREYA_VEC_PUSH(parser->arena, &program->functions,
                   FreyaFunction, function);
}

static void parse_struct_repr(Parser *parser, FreyaProgram *program,
                              int is_pub, int is_repr_c);

static void parse_struct(Parser *parser, FreyaProgram *program,
                         int is_pub) {
    parse_struct_repr(parser, program, is_pub, 0);
}

static void parse_struct_repr(Parser *parser, FreyaProgram *program,
                              int is_pub, int is_repr_c) {
    FreyaSpan span = advance(parser)->span; /* struct */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a struct name");
    FreyaStructDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_repr_c = is_repr_c;
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the struct name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *field_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a field name");
        FreyaStructField field;
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the field name");
        memset(&field, 0, sizeof field);
        field.name = field_name->text;
        field.span = field_name->span;
        field.type = freya_parser_parse_type(parser);
        field.is_pub = 1;
        FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField, field);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the field declaration");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the struct declaration");
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
}


static void parse_enum(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span; /* enum */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "an enum name");
    FreyaEnumDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.variants, sizeof(FreyaEnumVariant));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the enum name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *variant_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a variant name");
        FreyaEnumVariant variant;
        memset(&variant, 0, sizeof variant);
        variant.name = variant_name->text;
        variant.span = variant_name->span;
        if (match(parser, FREYA_TOK_LPAREN)) {
            variant.payload = freya_parser_parse_type(parser);
            freya_parser_expect(parser, FREYA_TOK_RPAREN,
                   "')' after the variant payload type");
        }
        FREYA_VEC_PUSH(parser->arena, &decl.variants, FreyaEnumVariant,
                       variant);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the variant declaration");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the enum declaration");
    FREYA_VEC_PUSH(parser->arena, &program->enums, FreyaEnumDecl, decl);
}

static void parse_trait(Parser *parser, FreyaProgram *program,
                        int is_pub) {
    FreyaSpan span = advance(parser)->span; /* trait */
    const FreyaToken *name =
        freya_parser_expect(parser, FREYA_TOK_IDENT, "a trait name");
    FreyaTraitDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.supertraits, sizeof(FreyaBound));
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the trait name");
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Supertraits: trait Named: Show + Eq: -- trait references
           separated by '+' and closed by a second ':'. Speculative:
           anything else rolls back to the body, which diagnoses a
           stray identifier as a non-function member. */
        size_t saved_pos = parser->pos;
        size_t saved_diags = parser->diags->items.count;
        int saved_failed = parser->failed;
        int saved_suppress = parser->suppress;
        size_t saved_errors = parser->error_count;
        int saved_pending_gt = parser->pending_gt;
        FreyaVec supers;
        freya_vec_init(&supers, sizeof(FreyaBound));
        for (;;) {
            FreyaBound bound;
            freya_parser_parse_trait_ref(parser, &bound);
            FREYA_VEC_PUSH(parser->arena, &supers, FreyaBound, bound);
            if (!match(parser, FREYA_TOK_PLUS)) {
                break;
            }
        }
        if (parser->error_count == saved_errors &&
            check(parser, FREYA_TOK_COLON)) {
            advance(parser); /* ':' closing the supertrait list */
            decl.supertraits = supers;
        } else {
            parser->pos = saved_pos;
            parser->diags->items.count = saved_diags;
            parser->failed = saved_failed;
            parser->suppress = saved_suppress;
            parser->error_count = saved_errors;
            parser->pending_gt = saved_pending_gt;
        }
    }
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int method_pub = match(parser, FREYA_TOK_PUB);
        if (!parse_method_into(parser, &decl.methods, method_pub,
                               1)) {
            freya_parser_error_at(parser, peek(parser)->span,
                     "a trait block may contain only function declarations");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
        skip_newlines(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the trait declaration");
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

static void parse_impl(Parser *parser, FreyaProgram *program) {
    FreyaSpan span = advance(parser)->span; /* impl */
    FreyaImplDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.span = span;
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.trait_args, sizeof(FreyaType *));
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Speculatively parse a trait reference; commit only when
           'for' follows, so impl Box<int>: stays an inherent impl. */
        size_t saved_pos = parser->pos;
        size_t saved_diags = parser->diags->items.count;
        int saved_failed = parser->failed;
        int saved_suppress = parser->suppress;
        size_t saved_errors = parser->error_count;
        int saved_pending_gt = parser->pending_gt;
        FreyaBound bound;
        freya_parser_parse_trait_ref(parser, &bound);
        if (parser->error_count == saved_errors &&
            check(parser, FREYA_TOK_FOR)) {
            advance(parser); /* for */
            decl.trait_name = bound.trait_name;
            decl.trait_module_alias = bound.module_alias;
            decl.trait_args = bound.type_args;
            decl.receiver = freya_parser_parse_type(parser);
        } else {
            parser->pos = saved_pos;
            parser->diags->items.count = saved_diags;
            parser->failed = saved_failed;
            parser->suppress = saved_suppress;
            parser->error_count = saved_errors;
            parser->pending_gt = saved_pending_gt;
            decl.receiver = freya_parser_parse_type(parser);
        }
    } else {
        decl.receiver = freya_parser_parse_type(parser);
    }
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the impl receiver type");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int is_pub = match(parser, FREYA_TOK_PUB);
        if (!parse_method_into(parser, &decl.methods, is_pub, 0)) {
            freya_parser_error_at(parser, peek(parser)->span,
                     "an impl block may contain only function declarations");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
        skip_newlines(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the impl block");
    FREYA_VEC_PUSH(parser->arena, &program->impls, FreyaImplDecl, decl);
}


/* Class sugar. A class desugars in the parser to a struct
   declaration plus one inherent impl (the class body): fields are
   struct fields with member visibility, methods are inherent impl
   methods, a constructor is a static method named new, a property
   getter is an inherent method named for the property, and a
   property setter is a var-self method named $set$<property>.
   class, static, property, and init are contextual: they are
   special only where a class or class member is expected, so
   existing identifiers keep working elsewhere. Self in a member
   signature or field type means the class type applied to its
   type parameters. */

static FreyaType *class_self_type(Parser *parser,
                                  const FreyaStructDecl *decl,
                                  FreyaSpan span) {
    FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, span);
    size_t i;
    type->struct_name = decl->name;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, param->span);
        arg->struct_name = param->name;
        FREYA_VEC_PUSH(parser->arena, &type->type_args, FreyaType *, arg);
    }
    return type;
}

static void rewrite_self_type(Parser *parser, FreyaType *type,
                              const FreyaStructDecl *decl) {
    size_t i;
    if (type == NULL) {
        return;
    }
    if (type->kind == FREYA_TYPE_STRUCT &&
        type->module_alias == NULL && type->struct_name != NULL &&
        strcmp(type->struct_name, "Self") == 0 &&
        type->type_args.count == 0) {
        FreyaType *self = class_self_type(parser, decl, type->span);
        *type = *self;
        return;
    }
    rewrite_self_type(parser, type->elem, decl);
    rewrite_self_type(parser, type->return_type, decl);
    for (i = 0; i < type->type_args.count; i++) {
        rewrite_self_type(parser,
                          *(FreyaType **)freya_vec_get(&type->type_args, i),
                          decl);
    }
    for (i = 0; i < type->params.count; i++) {
        rewrite_self_type(parser,
                          *(FreyaType **)freya_vec_get(&type->params, i),
                          decl);
    }
}

static void rewrite_self_signature(Parser *parser, FreyaFunction *function,
                                   const FreyaStructDecl *decl) {
    size_t i;
    rewrite_self_type(parser, function->return_type, decl);
    for (i = 0; i < function->params.count; i++) {
        FreyaParam *param =
            (FreyaParam *)freya_vec_get(&function->params, i);
        rewrite_self_type(parser, param->type, decl);
    }
}

static FreyaVec clone_type_params(Parser *parser, const FreyaVec *params) {
    FreyaVec out;
    size_t i;
    freya_vec_init(&out, sizeof(FreyaTypeParam));
    for (i = 0; i < params->count; i++) {
        FreyaTypeParam param =
            *(FreyaTypeParam *)freya_vec_get(params, i);
        FreyaVec bounds;
        size_t j;
        freya_vec_init(&bounds, sizeof(FreyaBound));
        for (j = 0; j < param.bounds.count; j++) {
            FREYA_VEC_PUSH(parser->arena, &bounds, FreyaBound,
                           *(FreyaBound *)freya_vec_get(&param.bounds, j));
        }
        param.bounds = bounds;
        FREYA_VEC_PUSH(parser->arena, &out, FreyaTypeParam, param);
    }
    return out;
}

static FreyaFunction *last_method(FreyaVec *methods) {
    return (FreyaFunction *)freya_vec_get(methods, methods->count - 1);
}

/* Builds the constructor prologue and epilogue once every field
   is known: var self = Class { matched: param, ... } before the
   written body, return self after it. Omitted fields are filled
   with their zero value by the checker/compiler pair that
   recognizes is_constructor_literal. */
void freya_parser_finish_constructor(Parser *parser,
                                     FreyaFunction *function,
                               const FreyaStructDecl *decl) {
    FreyaExpr *literal = freya_parser_new_expr(parser, FREYA_EXPR_STRUCT_LITERAL,
                                  function->span);
    FreyaStmt *prologue = freya_parser_new_stmt(parser, FREYA_STMT_VAR, function->span);
    FreyaStmt *epilogue =
        freya_parser_new_stmt(parser, FREYA_STMT_RETURN, function->span);
    FreyaExpr *self_name = freya_parser_new_expr(parser, FREYA_EXPR_NAME, function->span);
    FreyaVec body;
    size_t i;
    literal->text = decl->name;
    literal->is_constructor_literal = 1;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = freya_parser_new_type(parser, FREYA_TYPE_STRUCT, param->span);
        arg->struct_name = param->name;
        FREYA_VEC_PUSH(parser->arena, &literal->type_args, FreyaType *,
                       arg);
    }
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaStructField *field =
            (const FreyaStructField *)freya_vec_get(&decl->fields, i);
        size_t j;
        for (j = 0; j < function->params.count; j++) {
            const FreyaParam *param =
                (const FreyaParam *)freya_vec_get(&function->params, j);
            if (param->name != NULL && field->name != NULL &&
                strcmp(param->name, field->name) == 0) {
                FreyaFieldInit init;
                FreyaExpr *value =
                    freya_parser_new_expr(parser, FREYA_EXPR_NAME, param->span);
                value->text = param->name;
                memset(&init, 0, sizeof init);
                init.name = field->name;
                init.span = param->span;
                init.value = value;
                FREYA_VEC_PUSH(parser->arena, &literal->fields,
                               FreyaFieldInit, init);
                break;
            }
        }
    }
    prologue->name = "self";
    prologue->declared = class_self_type(parser, decl, function->span);
    prologue->expr = literal;
    self_name->text = "self";
    epilogue->expr = self_name;
    freya_vec_init(&body, sizeof(FreyaStmt *));
    FREYA_VEC_PUSH(parser->arena, &body, FreyaStmt *, prologue);
    for (i = 0; i < function->body.count; i++) {
        FREYA_VEC_PUSH(parser->arena, &body, FreyaStmt *,
                       *(FreyaStmt **)freya_vec_get(&function->body, i));
    }
    FREYA_VEC_PUSH(parser->arena, &body, FreyaStmt *, epilogue);
    function->body = body;
}

static int member_is(const Parser *parser, const char *word) {
    return check(parser, FREYA_TOK_IDENT) &&
           strcmp(peek(parser)->text, word) == 0;
}

static void parse_class(Parser *parser, FreyaProgram *program,
                        int is_pub) {
    FreyaSpan span = advance(parser)->span; /* class */
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a class name");
    FreyaStructDecl decl;
    FreyaImplDecl impl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_class = 1;
    freya_parser_parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    memset(&impl, 0, sizeof impl);
    impl.span = span;
    impl.is_class_body = 1;
    impl.type_params = clone_type_params(parser, &decl.type_params);
    freya_vec_init(&impl.trait_args, sizeof(FreyaType *));
    freya_vec_init(&impl.methods, sizeof(FreyaFunction));
    impl.receiver = class_self_type(parser, &decl, span);
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the class name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int member_pub = match(parser, FREYA_TOK_PUB);
        if (member_is(parser, "static") &&
            (peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION ||
             peek_at(parser, 1)->kind == FREYA_TOK_ASYNC)) {
            advance(parser); /* static */
            parse_method_into(parser, &impl.methods, member_pub, 0);
            last_method(&impl.methods)->is_class_member = 1;
            last_method(&impl.methods)->is_static = 1;
            rewrite_self_signature(parser, last_method(&impl.methods),
                                   &decl);
        } else if (member_is(parser, "property") &&
                   peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            FreyaSpan member_span = advance(parser)->span; /* property */
            const FreyaToken *prop_name = advance(parser);
            FreyaFunction function;
            memset(&function, 0, sizeof function);
            function.span = member_span;
            function.is_pub = member_pub;
            function.has_body = 1;
            function.is_class_member = 1;
            function.is_property = 1;
            freya_vec_init(&function.type_params,
                           sizeof(FreyaTypeParam));
            freya_vec_init(&function.params, sizeof(FreyaParam));
            freya_vec_init(&function.captures, sizeof(FreyaCapture));
            freya_vec_init(&function.body, sizeof(FreyaStmt *));
            if (member_is(parser, "set") &&
                peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
                char buffer[256];
                FreyaParam self_param;
                advance(parser); /* set */
                function.is_property_setter = 1;
                snprintf(buffer, sizeof buffer, "$set$%s", prop_name->text);
                function.name = freya_arena_strdup(parser->arena, buffer);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "self";
                self_param.span = member_span;
                self_param.is_var = 1;
                self_param.type =
                    class_self_type(parser, &decl, member_span);
                FREYA_VEC_PUSH(parser->arena, &function.params,
                               FreyaParam, self_param);
                parse_params(parser, &function.params);
                function.return_type =
                    freya_parser_new_type(parser, FREYA_TYPE_VOID, member_span);
            } else {
                FreyaParam self_param;
                function.name = prop_name->text;
                freya_parser_expect(parser, FREYA_TOK_COLON,
                       "':' after the property name");
                function.return_type = freya_parser_parse_type(parser);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "self";
                self_param.span = member_span;
                self_param.type =
                    class_self_type(parser, &decl, member_span);
                FREYA_VEC_PUSH(parser->arena, &function.params,
                               FreyaParam, self_param);
            }
            rewrite_self_signature(parser, &function, &decl);
            freya_parser_expect(parser, FREYA_TOK_COLON,
                   "':' after the property declaration");
            freya_parser_parse_block(parser, &function.body);
            freya_parser_expect(parser, FREYA_TOK_END,
                   "'end' to close the property");
            FREYA_VEC_PUSH(parser->arena, &impl.methods, FreyaFunction,
                           function);
        } else if (member_is(parser, "init") &&
                   peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
            FreyaSpan member_span = advance(parser)->span; /* init */
            FreyaFunction function;
            memset(&function, 0, sizeof function);
            function.name = "new";
            function.span = member_span;
            function.is_pub = member_pub;
            function.has_body = 1;
            function.is_class_member = 1;
            function.is_static = 1;
            function.is_constructor = 1;
            freya_vec_init(&function.type_params,
                           sizeof(FreyaTypeParam));
            freya_vec_init(&function.params, sizeof(FreyaParam));
            freya_vec_init(&function.captures, sizeof(FreyaCapture));
            freya_vec_init(&function.body, sizeof(FreyaStmt *));
            parse_params(parser, &function.params);
            function.return_type =
                class_self_type(parser, &decl, member_span);
            rewrite_self_signature(parser, &function, &decl);
            if (match(parser, FREYA_TOK_COLON)) {
                freya_parser_parse_block(parser, &function.body);
                freya_parser_expect(parser, FREYA_TOK_END,
                       "'end' to close the constructor");
            }
            FREYA_VEC_PUSH(parser->arena, &impl.methods, FreyaFunction,
                           function);
        } else if (check(parser, FREYA_TOK_FUNCTION) ||
                   (check(parser, FREYA_TOK_ASYNC) &&
                    peek_at(parser, 1)->kind == FREYA_TOK_FUNCTION)) {
            parse_method_into(parser, &impl.methods, member_pub, 0);
            last_method(&impl.methods)->is_class_member = 1;
            rewrite_self_signature(parser, last_method(&impl.methods),
                                   &decl);
        } else if (check(parser, FREYA_TOK_IDENT)) {
            const FreyaToken *field_name = advance(parser);
            FreyaStructField field;
            memset(&field, 0, sizeof field);
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the field name");
            field.name = field_name->text;
            field.span = field_name->span;
            field.type = freya_parser_parse_type(parser);
            field.is_pub = member_pub;
            rewrite_self_type(parser, field.type, &decl);
            FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField,
                           field);
        } else {
            freya_parser_error_at(parser, peek(parser)->span,
                     "a class body may contain fields, methods, "
                     "static methods, properties, and a constructor");
        }
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            freya_parser_expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the class member");
        }
        if (parser->suppress) {
            freya_parser_synchronize_member(parser);
            continue;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the class declaration");
    {
        size_t i;
        for (i = 0; i < impl.methods.count; i++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl.methods, i);
            if (method->is_constructor) {
                freya_parser_finish_constructor(parser, method, &decl);
            }
        }
    }
    FREYA_VEC_PUSH(parser->arena, &program->structs, FreyaStructDecl, decl);
    if (impl.methods.count > 0) {
        FREYA_VEC_PUSH(parser->arena, &program->impls, FreyaImplDecl, impl);
    }
}

static void parse_import(Parser *parser, FreyaProgram *program) {
    FreyaSpan span = advance(parser)->span; /* import */
    const FreyaToken *path =
        freya_parser_expect(parser, FREYA_TOK_STRING, "an import path string");
    const FreyaToken *alias;
    FreyaImport import;
    freya_parser_expect(parser, FREYA_TOK_AS, "'as' after the import path");
    /* async is a contextual keyword: it may name a module alias
       (import "std/async" as async), so the module keeps its
       natural name beside async function declarations. */
    alias = check(parser, FREYA_TOK_ASYNC)
                ? advance(parser)
                : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                      "a module alias");
    import.path = path->text;
    import.alias = alias->text;
    import.span = span;
    FREYA_VEC_PUSH(parser->arena, &program->imports, FreyaImport, import);
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        freya_parser_expect(parser, FREYA_TOK_NEWLINE,
               "a newline after the import declaration");
    }
}


static void parse_use(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span; /* use */
    const FreyaToken *alias =
        check(parser, FREYA_TOK_ASYNC)
            ? advance(parser)
            : freya_parser_expect(parser, FREYA_TOK_IDENT,
                                  "a module alias after 'use'");
    const FreyaToken *name;
    FreyaUse use;
    if (match(parser, FREYA_TOK_DOT)) {
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                      "a declaration name after '.' in 'use'");
        freya_parser_error_module_dot(parser, span, alias->text,
                                      name->text);
    } else {
        freya_parser_expect(parser, FREYA_TOK_COLONCOLON,
                            "'::' after the module alias in 'use'");
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                      "a declaration name after '::' in 'use'");
    }
    use.module_alias = alias->text;
    use.name = name->text;
    use.as_name = name->text;
    use.span = span;
    use.is_pub = is_pub;
    if (match(parser, FREYA_TOK_AS)) {
        use.as_name =
            freya_parser_expect(parser, FREYA_TOK_IDENT, "a name after 'as'")->text;
    }
    FREYA_VEC_PUSH(parser->arena, &program->uses, FreyaUse, use);
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        freya_parser_expect(parser, FREYA_TOK_NEWLINE,
               "a newline after the use declaration");
    }
}

/* Native testing declarations, recognized contextually at the top
   level so test, setup, teardown, and skip stay ordinary
   identifiers everywhere else:
       test "name": ... end
       test "name" skip: ... end
       setup: ... end
       teardown: ... end
   Each lowers to a void function with an internal name no source
   identifier can spell, so test code is unreachable from ordinary
   code. The checker decides whether bodies are checked at all:
   freya run/check/disasm ignore them, freya test checks and runs
   the entry file's blocks. */
static void parse_test_block(Parser *parser, FreyaProgram *program,
                             int kind) {
    /* kind: 0 test, 1 setup, 2 teardown */
    FreyaSpan span = advance(parser)->span; /* test/setup/teardown */
    FreyaFunction function;
    char internal[32];
    memset(&function, 0, sizeof function);
    function.span = span;
    function.has_body = 1;
    function.is_test = kind == 0;
    function.is_setup = kind == 1;
    function.is_teardown = kind == 2;
    snprintf(internal, sizeof internal, "$%s$%zu",
             kind == 0 ? "test" : kind == 1 ? "setup" : "teardown",
             parser->test_count++);
    function.name = freya_arena_strdup(parser->arena, internal);
    freya_vec_init(&function.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.captures, sizeof(FreyaCapture));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    function.return_type = freya_parser_new_type(parser, FREYA_TYPE_VOID, span);
    if (kind == 0) {
        const FreyaToken *name =
            freya_parser_expect(parser, FREYA_TOK_STRING, "a test name string");
        function.test_name = name->text;
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "skip") == 0) {
            advance(parser);
            function.test_skip = 1;
        }
    }
    freya_parser_expect(parser, FREYA_TOK_COLON,
           kind == 0 ? "':' after the test name"
                     : "':' after the setup/teardown block header");
    freya_parser_parse_block(parser, &function.body);
    freya_parser_expect(parser, FREYA_TOK_END, "'end' to close the test block");
    FREYA_VEC_PUSH(parser->arena, &program->functions, FreyaFunction,
                   function);
}

static int at_test_block(const Parser *parser, int *kind) {
    const FreyaToken *first;
    const FreyaToken *second;
    if (!check(parser, FREYA_TOK_IDENT)) {
        return 0;
    }
    first = peek(parser);
    second = peek_at(parser, 1);
    if (strcmp(first->text, "test") == 0 &&
        second->kind == FREYA_TOK_STRING) {
        *kind = 0;
        return 1;
    }
    if (second->kind == FREYA_TOK_COLON &&
        strcmp(first->text, "setup") == 0) {
        *kind = 1;
        return 1;
    }
    if (second->kind == FREYA_TOK_COLON &&
        strcmp(first->text, "teardown") == 0) {
        *kind = 2;
        return 1;
    }
    return 0;
}

static void parse_alias(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span;
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a type alias name");
    FreyaAliasDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' after the type alias name");
    decl.type = freya_parser_parse_type(parser);
    FREYA_VEC_PUSH(parser->arena, &program->aliases, FreyaAliasDecl, decl);
}
static void parse_const(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span;
    const FreyaToken *name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a constant name");
    FreyaConstDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the constant name");
    decl.type = freya_parser_parse_type(parser);
    freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' before the constant value");
    skip_newlines(parser);
    decl.value = freya_parser_parse_expr(parser);
    FREYA_VEC_PUSH(parser->arena, &program->constants, FreyaConstDecl, decl);
}

/* Builtin operator and iterator traits, declared synthetically in
   every module like Option; the loader keeps one copy. Signatures
   use Self for the implementing type. */
static FreyaType *builtin_named_type(Parser *parser, const char *name) {
    FreyaType *type = freya_parser_new_type(parser, FREYA_TYPE_STRUCT,
                               freya_span_make(0, 0, 1, 1));
    type->struct_name = name;
    return type;
}

static void add_builtin_trait(Parser *parser, FreyaProgram *program,
                              const char *name, const char *param_name,
                              const char *method_name, int var_self,
                              int takes_other, FreyaType *return_type) {
    FreyaTraitDecl decl;
    FreyaFunction method;
    FreyaParam self_param;
    memset(&decl, 0, sizeof decl);
    decl.name = name;
    decl.span = freya_span_make(0, 0, 1, 1);
    decl.is_pub = 1;
    decl.is_builtin = 1;
    freya_vec_init(&decl.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&decl.supertraits, sizeof(FreyaBound));
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    if (param_name != NULL) {
        FreyaTypeParam param;
        memset(&param, 0, sizeof param);
        param.name = param_name;
        param.span = decl.span;
        freya_vec_init(&param.bounds, sizeof(FreyaBound));
        FREYA_VEC_PUSH(parser->arena, &decl.type_params, FreyaTypeParam,
                       param);
    }
    memset(&method, 0, sizeof method);
    method.name = method_name;
    method.span = decl.span;
    method.is_pub = 1;
    method.has_body = 0;
    freya_vec_init(&method.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&method.params, sizeof(FreyaParam));
    freya_vec_init(&method.captures, sizeof(FreyaCapture));
    freya_vec_init(&method.body, sizeof(FreyaStmt *));
    memset(&self_param, 0, sizeof self_param);
    self_param.name = "self";
    self_param.span = decl.span;
    self_param.type = builtin_named_type(parser, "Self");
    self_param.is_var = var_self;
    FREYA_VEC_PUSH(parser->arena, &method.params, FreyaParam, self_param);
    if (takes_other) {
        FreyaParam other;
        memset(&other, 0, sizeof other);
        other.name = "other";
        other.span = decl.span;
        other.type = builtin_named_type(parser, "Self");
        FREYA_VEC_PUSH(parser->arena, &method.params, FreyaParam, other);
    }
    method.return_type = return_type;
    FREYA_VEC_PUSH(parser->arena, &decl.methods, FreyaFunction, method);
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

static void add_builtin_traits(Parser *parser, FreyaProgram *program) {
    FreyaType *option_item;
    add_builtin_trait(parser, program, "Add", NULL, "add", 0, 1,
                      builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Sub", NULL, "sub", 0, 1,
                      builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Mul", NULL, "mul", 0, 1,
                      builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Div", NULL, "div", 0, 1,
                      builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Mod", NULL, "mod", 0, 1,
                      builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Neg", NULL, "neg", 0, 0,
                      builtin_named_type(parser, "Self"));
    add_builtin_trait(parser, program, "Eq", NULL, "eq", 0, 1,
                      freya_parser_new_type(parser, FREYA_TYPE_BOOL,
                               freya_span_make(0, 0, 1, 1)));
    add_builtin_trait(parser, program, "Ord", NULL, "cmp", 0, 1,
                      freya_parser_new_type(parser, FREYA_TYPE_INT,
                               freya_span_make(0, 0, 1, 1)));
    /* Hash is a marker bound for map keys and set elements. The
       hash method is not callable; hashing is builtin for the
       hashable types and user impls are rejected. */
    add_builtin_trait(parser, program, "Hash", NULL, "hash", 0, 0,
                      freya_parser_new_type(parser, FREYA_TYPE_U64,
                               freya_span_make(0, 0, 1, 1)));
    option_item = builtin_named_type(parser, "Option");
    FREYA_VEC_PUSH(parser->arena, &option_item->type_args, FreyaType *,
                   builtin_named_type(parser, "Item"));
    add_builtin_trait(parser, program, "Iterator", "Item", "next", 1, 0,
                      option_item);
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
    parser.suppress = 0;
    parser.cap_reported = 0;
    parser.error_count = 0;
    parser.depth = 0;
    parser.pending_gt = 0;
    parser.no_struct_literal = 0;
    parser.no_range = 0;
    parser.test_count = 0;
    parser.concise = 0;
    parser.no_application = 0;
    parser.no_pipe = 0;
    parser.no_in = 0;
    freya_vec_init(&result.program.imports, sizeof(FreyaImport));
    freya_vec_init(&result.program.uses, sizeof(FreyaUse));
    freya_vec_init(&result.program.functions, sizeof(FreyaFunction));
    freya_vec_init(&result.program.structs, sizeof(FreyaStructDecl));
    freya_vec_init(&result.program.enums, sizeof(FreyaEnumDecl));
    freya_vec_init(&result.program.impls, sizeof(FreyaImplDecl));
    freya_vec_init(&result.program.traits, sizeof(FreyaTraitDecl));
    freya_vec_init(&result.program.aliases, sizeof(FreyaAliasDecl));
    freya_vec_init(&result.program.constants, sizeof(FreyaConstDecl));
    freya_vec_init(&result.program.macros, sizeof(FreyaMacroDecl));
    freya_vec_init(&result.program.item_macros, sizeof(FreyaItemMacro));
    freya_vec_init(&result.program.comptime_functions,
                   sizeof(FreyaComptimeDecl));
    {
        /* Builtin Option<T>: Some(T) | None. Declared here so every
           module sees the same generic enum; the loader keeps one
           copy when merging modules. */
        FreyaEnumDecl option;
        FreyaTypeParam param;
        FreyaEnumVariant some;
        FreyaEnumVariant none;
        FreyaType *payload;
        memset(&option, 0, sizeof option);
        option.name = "Option";
        option.is_pub = 1;
        option.is_builtin = 1;
        freya_vec_init(&option.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&option.variants, sizeof(FreyaEnumVariant));
        param.name = "T";
        param.span = freya_span_make(0, 0, 1, 1);
        freya_vec_init(&param.bounds, sizeof(FreyaBound));
        FREYA_VEC_PUSH(arena, &option.type_params, FreyaTypeParam, param);
        payload = freya_parser_new_type(&parser, FREYA_TYPE_STRUCT, param.span);
        payload->struct_name = "T";
        memset(&some, 0, sizeof some);
        some.name = "Some";
        some.payload = payload;
        memset(&none, 0, sizeof none);
        none.name = "None";
        FREYA_VEC_PUSH(arena, &option.variants, FreyaEnumVariant, some);
        FREYA_VEC_PUSH(arena, &option.variants, FreyaEnumVariant, none);
        FREYA_VEC_PUSH(arena, &result.program.enums, FreyaEnumDecl, option);
    }
    {
        FreyaEnumDecl result_decl;
        FreyaStructDecl pair;
        const char *names[2] = {"T", "E"};
        const char *variants[2] = {"Ok", "Err"};
        size_t i;
        memset(&result_decl, 0, sizeof result_decl);
        result_decl.name = "Result"; result_decl.is_pub = 1;
        result_decl.is_builtin = 1;
        freya_vec_init(&result_decl.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&result_decl.variants, sizeof(FreyaEnumVariant));
        for (i = 0; i < 2; i++) {
            FreyaTypeParam param; FreyaEnumVariant variant; FreyaType *payload;
            param.name = names[i]; param.span = freya_span_make(0,0,1,1);
            freya_vec_init(&param.bounds, sizeof(FreyaBound));
            FREYA_VEC_PUSH(arena, &result_decl.type_params, FreyaTypeParam, param);
            payload = freya_parser_new_type(&parser, FREYA_TYPE_STRUCT, param.span);
            payload->struct_name = names[i];
            memset(&variant, 0, sizeof variant);
            variant.name = variants[i]; variant.payload = payload;
            FREYA_VEC_PUSH(arena, &result_decl.variants, FreyaEnumVariant, variant);
        }
        FREYA_VEC_PUSH(arena, &result.program.enums, FreyaEnumDecl, result_decl);
        memset(&pair, 0, sizeof pair);
        pair.name = "Pair"; pair.is_pub = 1; pair.is_builtin = 1;
        freya_vec_init(&pair.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&pair.fields, sizeof(FreyaStructField));
        {
            const char *params[2] = {"A", "B"};
            const char *fields[2] = {"first", "second"};
            for (i = 0; i < 2; i++) {
                FreyaTypeParam param; FreyaStructField field; FreyaType *type;
                param.name = params[i]; param.span = freya_span_make(0,0,1,1);
                freya_vec_init(&param.bounds, sizeof(FreyaBound));
                FREYA_VEC_PUSH(arena, &pair.type_params, FreyaTypeParam, param);
                type = freya_parser_new_type(&parser, FREYA_TYPE_STRUCT, param.span);
                type->struct_name = params[i];
                field.name = fields[i]; field.span = param.span; field.type = type;
                field.is_pub = 1;
                FREYA_VEC_PUSH(arena, &pair.fields, FreyaStructField, field);
            }
        }
        FREYA_VEC_PUSH(arena, &result.program.structs, FreyaStructDecl, pair);
    }
    {
        /* Builtin JsonValue for json::parse/json::stringify:
           Null | Bool(bool) | Number(float) | String(string) |
           Array(JsonValue[]) | Object(Map<string, JsonValue>).
           Non-generic and recursive through heap payloads. */
        FreyaEnumDecl json;
        static const char *const names[6] = {
            "Null", "Bool", "Number", "String", "Array", "Object"};
        size_t i;
        memset(&json, 0, sizeof json);
        json.name = "JsonValue"; json.is_pub = 1; json.is_builtin = 1;
        freya_vec_init(&json.type_params, sizeof(FreyaTypeParam));
        freya_vec_init(&json.variants, sizeof(FreyaEnumVariant));
        for (i = 0; i < 6; i++) {
            FreyaEnumVariant variant;
            memset(&variant, 0, sizeof variant);
            variant.name = names[i];
            variant.span = freya_span_make(0, 0, 1, 1);
            if (i == 1) {
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_BOOL,
                                           variant.span);
            } else if (i == 2) {
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_FLOAT,
                                           variant.span);
            } else if (i == 3) {
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_STRING,
                                           variant.span);
            } else if (i == 4) {
                FreyaType *elem = builtin_named_type(&parser,
                                                     "JsonValue");
                variant.payload = freya_parser_new_type(&parser, FREYA_TYPE_ARRAY,
                                           variant.span);
                variant.payload->elem = elem;
            } else if (i == 5) {
                FreyaType *map = freya_parser_new_type(&parser, FREYA_TYPE_MAP,
                                          variant.span);
                map->struct_name = "Map";
                FREYA_VEC_PUSH(arena, &map->type_args, FreyaType *,
                               freya_parser_new_type(&parser, FREYA_TYPE_STRING,
                                        variant.span));
                FREYA_VEC_PUSH(arena, &map->type_args, FreyaType *,
                               builtin_named_type(&parser,
                                                  "JsonValue"));
                variant.payload = map;
            }
            FREYA_VEC_PUSH(arena, &json.variants, FreyaEnumVariant,
                           variant);
        }
        FREYA_VEC_PUSH(arena, &result.program.enums, FreyaEnumDecl,
                       json);
    }
    add_builtin_traits(&parser, &result.program);
    skip_newlines(&parser);
    freya_parser_concise_header(&parser);
    skip_newlines(&parser);
    while (!check(&parser, FREYA_TOK_EOF)) {
        int is_pub = match(&parser, FREYA_TOK_PUB);
        int test_kind = 0;
        if (check(&parser, FREYA_TOK_GENERATOR)) {
            advance(&parser);
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                freya_parser_error_at(&parser, peek(&parser)->span,
                         "'function' after 'generator' in a generator "
                         "function declaration");
            }
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 1, 0, 0);
        } else if (check(&parser, FREYA_TOK_ASYNC)) {
            int is_unsafe = 0;
            advance(&parser);
            if (match(&parser, FREYA_TOK_UNSAFE)) {
                is_unsafe = 1;
            }
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                freya_parser_error_at(&parser, peek(&parser)->span,
                         "'function' after 'async' in an async "
                         "function declaration");
            }
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, 1, is_unsafe);
        } else if (check(&parser, FREYA_TOK_UNSAFE) &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_EXTERN) {
            parse_bodyless_function(&parser, &result.program,
                                    is_pub, 0);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "host") == 0 &&
                   peek_at(&parser, 1)->kind ==
                       FREYA_TOK_FUNCTION) {
            parse_bodyless_function(&parser, &result.program,
                                    is_pub, 1);
        } else if (check(&parser, FREYA_TOK_UNSAFE)) {
            int is_async = 0;
            advance(&parser); /* unsafe */
            if (match(&parser, FREYA_TOK_ASYNC)) {
                is_async = 1;
            }
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                freya_parser_error_at(&parser, peek(&parser)->span,
                         "'function' or 'extern function' after "
                         "'unsafe' in a function declaration");
            }
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, is_async, 1);
        } else if (check(&parser, FREYA_TOK_FUNCTION)) {
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, 0, 0);
        } else if (check(&parser, FREYA_TOK_STRUCT)) {
            parse_struct(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "repr") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_LPAREN &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_IDENT &&
                   strcmp(peek_at(&parser, 2)->text, "c") == 0 &&
                   peek_at(&parser, 3)->kind == FREYA_TOK_RPAREN &&
                   peek_at(&parser, 4)->kind == FREYA_TOK_STRUCT) {
            advance(&parser); /* repr */
            advance(&parser); /* ( */
            advance(&parser); /* c */
            advance(&parser); /* ) */
            parse_struct_repr(&parser, &result.program, is_pub, 1);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "class") == 0) {
            parse_class(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_ENUM)) {
            parse_enum(&parser, &result.program, is_pub);
        } else if (!is_pub && check(&parser, FREYA_TOK_IMPL)) {
            parse_impl(&parser, &result.program);
        } else if (check(&parser, FREYA_TOK_TRAIT)) {
            parse_trait(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_TYPE)) {
            parse_alias(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_CONST)) {
            parse_const(&parser, &result.program, is_pub);
        } else if (!is_pub && check(&parser, FREYA_TOK_IMPORT)) {
            parse_import(&parser, &result.program);
        } else if (!is_pub && at_test_block(&parser, &test_kind)) {
            parse_test_block(&parser, &result.program, test_kind);
        } else if (check(&parser, FREYA_TOK_USE)) {
            parse_use(&parser, &result.program, is_pub);
        } else if (parser.concise &&
                   freya_parser_at_concise_decl(&parser)) {
            freya_parser_parse_concise_decl(&parser,
                                            &result.program,
                                            is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "enable") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_COLON) {
            freya_parser_error_at(
                &parser, peek(&parser)->span,
                "'enable: concise;' must be the first "
                "declaration in the file");
            freya_parser_synchronize_item(&parser);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "macro_rules") == 0) {
            freya_parser_parse_macro_decl(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "template") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_LPAREN) {
            freya_parser_parse_template_decl(&parser, &result.program, is_pub, 0);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "macro") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_LPAREN) {
            freya_parser_parse_template_decl(&parser, &result.program, is_pub, 1);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "comptime") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_FUNCTION) {
            freya_parser_parse_comptime_decl(&parser, &result.program, is_pub);
        } else if (!is_pub && freya_parser_at_macro_invocation(&parser)) {
            freya_parser_parse_item_macro(&parser, &result.program);
        } else {
            if (freya_parser_report_error(&parser)) {
                freya_diag_add_ex(
                    arena, diags, peek(&parser)->span,
                    "expected a declaration", NULL,
                    "expected an import, use, function, host function, struct, class, enum, trait, type, const, test, setup, teardown, macro, template, or "
                    "impl declaration, found %s",
                    freya_token_kind_name(peek(&parser)->kind));
            }
            advance(&parser);
        }
        if (parser.suppress) {
            /* Recover at the next declaration so one bad item
               does not hide errors in the rest of the file. */
            freya_parser_synchronize_item(&parser);
            continue;
        }
        skip_newlines(&parser);
    }
    return result;
}

/* Token-slice sub-parsers for macro expansion. Each appends an
   EOF token to a copy of the slice, parses one construct, and
   succeeds only when the whole slice is consumed. Diagnostics
   go to the caller's list; fragment matching passes a scratch
   list and discards it on failure. */
static Parser slice_parser(FreyaArena *arena, const FreyaToken *tokens,
                           size_t count, FreyaDiagList *diags,
                           FreyaToken **copy_out) {
    Parser parser;
    FreyaToken *copy = (FreyaToken *)freya_arena_alloc(
        arena, (count + 1) * sizeof *copy);
    memcpy(copy, tokens, count * sizeof *copy);
    memset(&copy[count], 0, sizeof copy[count]);
    copy[count].kind = FREYA_TOK_EOF;
    copy[count].span =
        count > 0 ? tokens[count - 1].span : freya_span_make(0, 0, 1, 1);
    memset(&parser, 0, sizeof parser);
    parser.arena = arena;
    parser.tokens = copy;
    parser.count = count + 1;
    parser.diags = diags;
    *copy_out = copy;
    return parser;
}

FreyaExpr *freya_parse_expr_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count,
                                   FreyaDiagList *diags) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    FreyaExpr *expr;
    skip_newlines(&parser);
    expr = freya_parser_parse_expr(&parser);
    skip_newlines(&parser);
    if (parser.failed || !check(&parser, FREYA_TOK_EOF)) {
        return NULL;
    }
    return expr;
}

FreyaType *freya_parse_type_tokens(FreyaArena *arena,
                                   const FreyaToken *tokens,
                                   size_t count,
                                   FreyaDiagList *diags) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    FreyaType *type;
    skip_newlines(&parser);
    type = freya_parser_parse_type(&parser);
    skip_newlines(&parser);
    if (parser.failed || !check(&parser, FREYA_TOK_EOF)) {
        return NULL;
    }
    return type;
}

int freya_parse_stmts_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags, FreyaVec *body_out) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    freya_vec_init(body_out, sizeof(FreyaStmt *));
    skip_newlines(&parser);
    while (!check(&parser, FREYA_TOK_EOF)) {
        FreyaStmt *stmt = freya_parser_parse_stmt(&parser);
        FREYA_VEC_PUSH(arena, body_out, FreyaStmt *, stmt);
        skip_newlines(&parser);
        if (parser.failed) {
            return 0;
        }
    }
    return !parser.failed;
}

int freya_parse_stmt_tokens(FreyaArena *arena,
                            const FreyaToken *tokens, size_t count,
                            FreyaDiagList *diags,
                            FreyaStmt **stmt_out) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    skip_newlines(&parser);
    *stmt_out = freya_parser_parse_stmt(&parser);
    skip_newlines(&parser);
    return !parser.failed && check(&parser, FREYA_TOK_EOF);
}

FreyaPattern *freya_parse_pattern_tokens(FreyaArena *arena,
                                        const FreyaToken *tokens,
                                        size_t count,
                                        FreyaDiagList *diags) {
    FreyaToken *copy;
    Parser parser = slice_parser(arena, tokens, count, diags, &copy);
    FreyaPattern *pattern;
    skip_newlines(&parser);
    pattern = freya_parser_parse_pattern(&parser);
    skip_newlines(&parser);
    if (parser.failed || !check(&parser, FREYA_TOK_EOF)) {
        return NULL;
    }
    return pattern;
}

int freya_parse_items_tokens(FreyaArena *arena,
                             const FreyaToken *tokens, size_t count,
                             FreyaDiagList *diags,
                             FreyaProgram *program_out) {
    FreyaToken *copy = (FreyaToken *)freya_arena_alloc(
        arena, (count + 1) * sizeof *copy);
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    size_t i;
    size_t kept;
    memcpy(copy, tokens, count * sizeof *copy);
    memset(&copy[count], 0, sizeof copy[count]);
    copy[count].kind = FREYA_TOK_EOF;
    copy[count].span =
        count > 0 ? tokens[count - 1].span : freya_span_make(0, 0, 1, 1);
    freya_vec_init(&lexed.tokens, sizeof(FreyaToken));
    for (i = 0; i <= count; i++) {
        FREYA_VEC_PUSH(arena, &lexed.tokens, FreyaToken, copy[i]);
    }
    parsed = freya_parse(arena, &lexed, diags);
    *program_out = parsed.program;
    /* The fragment parse inserted the builtin declarations;
       the host program already has them, so drop the copies. */
    kept = 0;
    for (i = 0; i < program_out->enums.count; i++) {
        FreyaEnumDecl *decl = (FreyaEnumDecl *)freya_vec_get(
            &program_out->enums, i);
        if (!decl->is_builtin) {
            *(FreyaEnumDecl *)freya_vec_get(&program_out->enums,
                                            kept++) = *decl;
        }
    }
    program_out->enums.count = kept;
    kept = 0;
    for (i = 0; i < program_out->structs.count; i++) {
        FreyaStructDecl *decl = (FreyaStructDecl *)freya_vec_get(
            &program_out->structs, i);
        if (!decl->is_builtin) {
            *(FreyaStructDecl *)freya_vec_get(
                &program_out->structs, kept++) = *decl;
        }
    }
    program_out->structs.count = kept;
    kept = 0;
    for (i = 0; i < program_out->traits.count; i++) {
        FreyaTraitDecl *decl = (FreyaTraitDecl *)freya_vec_get(
            &program_out->traits, i);
        if (!decl->is_builtin) {
            *(FreyaTraitDecl *)freya_vec_get(&program_out->traits,
                                             kept++) = *decl;
        }
    }
    program_out->traits.count = kept;
    return !freya_diag_has_errors(diags);
}
