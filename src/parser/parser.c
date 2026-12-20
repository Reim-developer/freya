#include "freya/parser.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Each nesting level recurses through the whole precedence chain
   (parse_expr down to parse_primary), so the depth limit is also a
   stack budget: 256 levels overflow the 1 MiB default Windows
   stack in test_hostile, while 64 stays well inside it on every
   platform and is far beyond hand-written nesting. */
#define FREYA_MAX_EXPR_DEPTH 64

typedef struct {
    FreyaArena *arena;
    const FreyaToken *tokens;
    size_t count;
    size_t pos;
    FreyaDiagList *diags;
    int failed;
    int depth;
    int pending_gt; /* second '>' of a '>>' split in type arguments */
    int no_struct_literal; /* match scrutinee: { opens the arms */
    int no_range; /* slice bounds: .. separates the bounds */
    size_t test_count; /* internal names for test/setup/teardown */
} Parser;

static const FreyaToken *peek(const Parser *parser) {
    return &parser->tokens[parser->pos];
}

static const FreyaToken *peek_at(const Parser *parser, size_t ahead) {
    size_t pos = parser->pos + ahead;
    if (pos >= parser->count) {
        pos = parser->count - 1;
    }
    return &parser->tokens[pos];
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

/* Consumes a '>' closing type arguments. A '>>' token closing two
   nested generic types is split: the first call consumes the token
   and records the second '>', the next call consumes the record. */
static int expect_gt(Parser *parser) {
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
    expect(parser, FREYA_TOK_GT, "'>' after type arguments");
    return 0;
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
    freya_vec_init(&expr->arms, sizeof(FreyaMatchArm));
    freya_vec_init(&expr->captures, sizeof(FreyaCapture));
    freya_vec_init(&expr->arg_names, sizeof(const char *));
    freya_vec_init(&expr->interp_parts, sizeof(FreyaInterpPart));
    freya_vec_init(&expr->dyn_vtable, sizeof(FreyaDynVtableEntry));
    expr->core_method = -1;
    expr->variant_index = (size_t)-1;
    return expr;
}

static FreyaStmt *new_stmt(Parser *parser, FreyaStmtKind kind,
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

static FreyaType *new_type(Parser *parser, FreyaTypeKind kind,
                           FreyaSpan span) {
    FreyaType *type = (FreyaType *)freya_arena_alloc(parser->arena, sizeof *type);
    type->kind = kind;
    type->span = span;
    freya_vec_init(&type->type_args, sizeof(FreyaType *));
    freya_vec_init(&type->params, sizeof(FreyaType *));
    return type;
}


/* Declarative macros (macro_rules). A declaration stores each
   rule's matcher and transcriber as token slices; an invocation
   stores its argument tokens. Neither is expanded here: the
   loader first qualifies names across modules, then
   freya_expand_macros (src/parser/macro.c) matches token trees
   and parses the transcribed tokens. Expansion is therefore
   structural, never textual, and a macro may be invoked before
   its declaration in the same module. */

static void expect_statement_end(Parser *parser);

static int is_open_delimiter(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
           kind == FREYA_TOK_LBRACE;
}

static FreyaTokenKind close_delimiter(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN    ? FREYA_TOK_RPAREN
           : kind == FREYA_TOK_LBRACKET ? FREYA_TOK_RBRACKET
                                        : FREYA_TOK_RBRACE;
}

/* Consumes a balanced delimiter group starting at the current
   token and returns the tokens inside it, copied to the arena.
   Newlines are kept: they separate statements in a transcriber
   or a stmt fragment. The matcher skips them, so layout never
   affects matching. */
static const FreyaToken *collect_delimited(Parser *parser,
                                           size_t *count_out,
                                           FreyaSpan span) {
    FreyaTokenKind open = peek(parser)->kind;
    FreyaTokenKind close = close_delimiter(open);
    size_t start;
    size_t depth = 0;
    size_t i;
    size_t kept = 0;
    FreyaToken *copy;
    advance(parser); /* open */
    start = parser->pos;
    while (!check(parser, FREYA_TOK_EOF)) {
        FreyaTokenKind kind = peek(parser)->kind;
        if (is_open_delimiter(kind)) {
            depth++;
        } else if (kind == FREYA_TOK_RPAREN ||
                   kind == FREYA_TOK_RBRACKET ||
                   kind == FREYA_TOK_RBRACE) {
            if (depth == 0) {
                if (kind != close) {
                    error_at(parser, peek(parser)->span,
                             "mismatched delimiter in macro tokens");
                }
                break;
            }
            depth--;
        }
        advance(parser);
    }
    if (check(parser, FREYA_TOK_EOF)) {
        error_at(parser, span, "unterminated macro token group");
    } else {
        advance(parser); /* close */
    }
    copy = (FreyaToken *)freya_arena_alloc(
        parser->arena,
        (parser->pos - start == 0 ? 1 : parser->pos - start) *
            sizeof *copy);
    for (i = start; i + 1 < parser->pos; i++) {
        copy[kept++] = parser->tokens[i];
    }
    *count_out = kept;
    return copy;
}

/* name!(...) or alias.name!(...) ahead of the cursor. */
static int at_macro_invocation(const Parser *parser) {
    if (!check(parser, FREYA_TOK_IDENT)) {
        return 0;
    }
    if (peek_at(parser, 1)->kind == FREYA_TOK_BANG &&
        is_open_delimiter(peek_at(parser, 2)->kind)) {
        return 1;
    }
    return peek_at(parser, 1)->kind == FREYA_TOK_DOT &&
           peek_at(parser, 2)->kind == FREYA_TOK_IDENT &&
           peek_at(parser, 3)->kind == FREYA_TOK_BANG &&
           is_open_delimiter(peek_at(parser, 4)->kind);
}

static FreyaExpr *parse_macro_call_expr(Parser *parser) {
    const FreyaToken *first = advance(parser); /* name or alias */
    FreyaExpr *expr = new_expr(parser, FREYA_EXPR_MACRO_CALL,
                               first->span);
    if (match(parser, FREYA_TOK_DOT)) {
        expr->module_alias = first->text;
        expr->text = expect(parser, FREYA_TOK_IDENT,
                            "a macro name after '.'")
                         ->text;
    } else {
        expr->text = first->text;
    }
    expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
    expr->macro_tokens =
        collect_delimited(parser, &expr->macro_token_count,
                          first->span);
    return expr;
}

static FreyaStmt *parse_macro_call_stmt(Parser *parser) {
    const FreyaToken *first = advance(parser);
    FreyaStmt *stmt = new_stmt(parser, FREYA_STMT_MACRO_CALL,
                               first->span);
    if (match(parser, FREYA_TOK_DOT)) {
        stmt->macro_module_alias = first->text;
        stmt->name = expect(parser, FREYA_TOK_IDENT,
                            "a macro name after '.'")
                         ->text;
    } else {
        stmt->name = first->text;
    }
    expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
    stmt->macro_tokens =
        collect_delimited(parser, &stmt->macro_token_count,
                          first->span);
    expect_statement_end(parser);
    return stmt;
}

/* macro_rules! name:
       (matcher) => { transcriber }
       (matcher) => { transcriber }
   end
   Rules are separated by commas or newlines. The matcher
   delimiter may be (), [], or {}; the transcriber delimiter
   likewise. */
static void parse_macro_decl(Parser *parser, FreyaProgram *program,
                             int is_pub) {
    FreyaMacroDecl decl;
    const FreyaToken *name;
    memset(&decl, 0, sizeof decl);
    decl.is_pub = is_pub;
    decl.kind = FREYA_MACRO_RULES;
    freya_vec_init(&decl.params, sizeof(FreyaMacroParam));
    freya_vec_init(&decl.comptime_helpers, sizeof(FreyaComptimeDecl));
    advance(parser); /* macro_rules */
    expect(parser, FREYA_TOK_BANG, "'!' after macro_rules");
    name = expect(parser, FREYA_TOK_IDENT, "a macro name");
    decl.name = name->text;
    decl.span = name->span;
    freya_vec_init(&decl.rules, sizeof(FreyaMacroRule));
    expect(parser, FREYA_TOK_COLON, "':' after the macro name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) &&
           !check(parser, FREYA_TOK_EOF)) {
        FreyaMacroRule rule;
        memset(&rule, 0, sizeof rule);
        rule.span = peek(parser)->span;
        if (!is_open_delimiter(peek(parser)->kind)) {
            error_at(parser, peek(parser)->span,
                     "expected a macro rule matcher in (), [], or {}");
            break;
        }
        rule.matcher =
            collect_delimited(parser, &rule.matcher_count, rule.span);
        skip_newlines(parser);
        expect(parser, FREYA_TOK_FAT_ARROW,
               "'=>' between a macro matcher and transcriber");
        skip_newlines(parser);
        if (!is_open_delimiter(peek(parser)->kind)) {
            error_at(parser, peek(parser)->span,
                     "expected a macro transcriber in (), [], or {}");
            break;
        }
        rule.transcriber = collect_delimited(
            parser, &rule.transcriber_count, rule.span);
        FREYA_VEC_PUSH(parser->arena, &decl.rules, FreyaMacroRule,
                       rule);
        skip_newlines(parser);
        match(parser, FREYA_TOK_COMMA);
        skip_newlines(parser);
        if (parser->failed) {
            break;
        }
    }
    if (decl.rules.count == 0 && !parser->failed) {
        error_at(parser, decl.span,
                 "macro_rules declaration has no rules");
    }
    expect(parser, FREYA_TOK_END, "'end' to close macro_rules");
    FREYA_VEC_PUSH(parser->arena, &program->macros, FreyaMacroDecl,
                   decl);
}

static FreyaType *parse_type(Parser *parser);

/* Templates, AST macros, and comptime functions (after Nim).
 *
 *   template name(x: expr, y: int, rest: expr...) -> int:
 *       body statements; return gives the value
 *   end
 *   macro name(node: ast) -> ast:
 *       body statements running at compile time; return an Ast
 *   end
 *   comptime function helper(x: int) -> int:
 *       body statements, callable only from AST macros
 *   end
 *
 * template, macro, and comptime are contextual: they introduce
 * a declaration only in declaration position in these forms and
 * remain ordinary identifiers elsewhere. The body is stored as
 * a token slice; expansion (src/parser/macro.c) substitutes
 * template parameters and the compile-time evaluator
 * (src/comptime/macro_eval.c) runs AST macro bodies. */

/* Whether the fn token at pos opens a lambda body (fn(...) ->
   T: ... end) rather than a function type (fn(...) -> T). */
static int fn_opens_lambda(const Parser *parser, size_t pos) {
    size_t i = pos + 1;
    int depth = 0;
    if (i >= parser->count ||
        parser->tokens[i].kind != FREYA_TOK_LPAREN) {
        return 0;
    }
    for (; i < parser->count; i++) {
        FreyaTokenKind kind = parser->tokens[i].kind;
        if (kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
            kind == FREYA_TOK_LBRACE) {
            depth++;
        } else if (kind == FREYA_TOK_RPAREN ||
                   kind == FREYA_TOK_RBRACKET ||
                   kind == FREYA_TOK_RBRACE) {
            depth--;
            if (depth == 0) {
                i++;
                break;
            }
        }
    }
    if (i < parser->count &&
        parser->tokens[i].kind == FREYA_TOK_ARROW) {
        i++;
        depth = 0;
        for (; i < parser->count; i++) {
            FreyaTokenKind kind = parser->tokens[i].kind;
            if (kind == FREYA_TOK_LPAREN ||
                kind == FREYA_TOK_LBRACKET ||
                kind == FREYA_TOK_LBRACE ||
                kind == FREYA_TOK_LT) {
                depth++;
            } else if (kind == FREYA_TOK_RPAREN ||
                       kind == FREYA_TOK_RBRACKET ||
                       kind == FREYA_TOK_RBRACE ||
                       kind == FREYA_TOK_GT) {
                if (depth == 0) {
                    return 0;
                }
                depth--;
            } else if (depth == 0 && kind == FREYA_TOK_COLON) {
                return 1;
            } else if (depth == 0 &&
                       (kind == FREYA_TOK_NEWLINE ||
                        kind == FREYA_TOK_COMMA ||
                        kind == FREYA_TOK_ASSIGN ||
                        kind == FREYA_TOK_EOF)) {
                return 0;
            }
        }
        return 0;
    }
    return i < parser->count &&
           parser->tokens[i].kind == FREYA_TOK_COLON;
}

/* Whether the token at pos opens a block closed by end. The
   body collector counts these against end tokens; every end in
   a well-formed body closes exactly one opener. */
static int token_opens_block(const Parser *parser, size_t pos) {
    const FreyaToken *token = &parser->tokens[pos];
    switch (token->kind) {
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_IMPL:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_IF:
    case FREYA_TOK_WHILE:
    case FREYA_TOK_FOR:
    case FREYA_TOK_MATCH:
        return 1;
    case FREYA_TOK_FN:
        return fn_opens_lambda(parser, pos);
    case FREYA_TOK_IDENT:
        if (token->text == NULL) {
            return 0;
        }
        if (strcmp(token->text, "class") == 0 ||
            strcmp(token->text, "macro_rules") == 0) {
            return 1;
        }
        /* template/macro/comptime declarations and quote_block /
           quote_item forms open an end block when followed by a
           name or colon. */
        if ((strcmp(token->text, "template") == 0 ||
             strcmp(token->text, "macro") == 0 ||
             strcmp(token->text, "comptime") == 0) &&
            pos + 1 < parser->count &&
            parser->tokens[pos + 1].kind == FREYA_TOK_IDENT) {
            return 1;
        }
        if ((strcmp(token->text, "quote_block") == 0 ||
             strcmp(token->text, "quote_item") == 0) &&
            pos + 1 < parser->count &&
            parser->tokens[pos + 1].kind == FREYA_TOK_COLON) {
            return 1;
        }
        if ((strcmp(token->text, "test") == 0 ||
             strcmp(token->text, "setup") == 0 ||
             strcmp(token->text, "teardown") == 0) &&
            pos + 1 < parser->count &&
            (parser->tokens[pos + 1].kind == FREYA_TOK_STRING ||
             parser->tokens[pos + 1].kind == FREYA_TOK_COLON)) {
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

/* Collects body tokens up to the end that closes the current
   declaration, consuming that end. The colon opening the body
   must already be consumed. */
static const FreyaToken *collect_body_tokens(Parser *parser,
                                             size_t *count_out,
                                             FreyaSpan span,
                                             const char *what) {
    size_t start = parser->pos;
    size_t i;
    int depth = 0;
    FreyaToken *copy;
    skip_newlines(parser);
    start = parser->pos;
    while (!check(parser, FREYA_TOK_EOF)) {
        if (check(parser, FREYA_TOK_END) && depth == 0) {
            break;
        }
        if (token_opens_block(parser, parser->pos)) {
            depth++;
        } else if (check(parser, FREYA_TOK_END)) {
            depth--;
        }
        advance(parser);
    }
    if (check(parser, FREYA_TOK_EOF)) {
        error_at(parser, span, what);
        *count_out = 0;
        return NULL;
    }
    copy = (FreyaToken *)freya_arena_alloc(
        parser->arena,
        (parser->pos - start == 0 ? 1 : parser->pos - start) *
            sizeof *copy);
    for (i = start; i < parser->pos; i++) {
        copy[i - start] = parser->tokens[i];
    }
    *count_out = parser->pos - start;
    advance(parser); /* end */
    return copy;
}

static int is_fragment_kind(const char *text) {
    static const char *const kinds[] = {"expr", "ident", "ty",
                                        "stmt", "literal", "tt",
                                        "pat"};
    size_t i;
    for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        if (strcmp(text, kinds[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* Parses (name: kind-or-type, ...) for a template or AST macro.
   For an AST macro every parameter must be ast or ast... . */
static void parse_macro_params(Parser *parser, FreyaMacroDecl *decl,
                               int is_ast_macro) {
    expect(parser, FREYA_TOK_LPAREN,
           "'(' after the macro or template name");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaMacroParam param;
            const FreyaToken *name;
            memset(&param, 0, sizeof param);
            name = expect(parser, FREYA_TOK_IDENT,
                          "a parameter name");
            param.name = name->text;
            param.span = name->span;
            expect(parser, FREYA_TOK_COLON,
                   "':' after the parameter name");
            skip_newlines(parser);
            if (is_ast_macro) {
                const FreyaToken *kind = expect(
                    parser, FREYA_TOK_IDENT,
                    "'ast' as the macro parameter type");
                if (kind->text == NULL ||
                    strcmp(kind->text, "ast") != 0) {
                    error_at(parser, kind->span,
                             "AST macro parameters have type ast; "
                             "typed values belong in a template");
                }
                param.fragment_kind = "ast";
            } else if (check(parser, FREYA_TOK_IDENT) &&
                       peek(parser)->text != NULL &&
                       is_fragment_kind(peek(parser)->text) &&
                       peek_at(parser, 1)->kind != FREYA_TOK_DOT &&
                       peek_at(parser, 1)->kind != FREYA_TOK_LT &&
                       peek_at(parser, 1)->kind !=
                           FREYA_TOK_LBRACKET) {
                param.fragment_kind = advance(parser)->text;
            } else {
                param.type = parse_type(parser);
            }
            if (match(parser, FREYA_TOK_ELLIPSIS)) {
                param.is_variadic = 1;
            }
            FREYA_VEC_PUSH(parser->arena, &decl->params,
                           FreyaMacroParam, param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RPAREN)) {
                break;
            }
        }
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RPAREN,
           "')' after the parameter list");
    {
        size_t i;
        for (i = 0; i + 1 < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(
                    &decl->params, i);
            if (param->is_variadic) {
                error_at(parser, param->span,
                         "only the last parameter may be variadic "
                         "(...)");
            }
        }
    }
}

static void parse_template_decl(Parser *parser,
                                FreyaProgram *program, int is_pub,
                                int is_ast_macro) {
    FreyaMacroDecl decl;
    const FreyaToken *name;
    memset(&decl, 0, sizeof decl);
    decl.is_pub = is_pub;
    decl.kind = is_ast_macro ? FREYA_MACRO_AST : FREYA_MACRO_TEMPLATE;
    freya_vec_init(&decl.rules, sizeof(FreyaMacroRule));
    freya_vec_init(&decl.params, sizeof(FreyaMacroParam));
    freya_vec_init(&decl.comptime_helpers, sizeof(FreyaComptimeDecl));
    advance(parser); /* template or macro */
    name = expect(parser, FREYA_TOK_IDENT,
                  is_ast_macro ? "a macro name" : "a template name");
    decl.name = name->text;
    decl.span = name->span;
    parse_macro_params(parser, &decl, is_ast_macro);
    if (match(parser, FREYA_TOK_ARROW)) {
        if (is_ast_macro) {
            const FreyaToken *ret = expect(
                parser, FREYA_TOK_IDENT,
                "'ast' as the macro return type");
            if (ret->text == NULL || strcmp(ret->text, "ast") != 0) {
                error_at(parser, ret->span,
                         "an AST macro returns ast");
            }
        } else {
            decl.return_type = parse_type(parser);
        }
    } else if (is_ast_macro) {
        error_at(parser, name->span,
                 "an AST macro declares -> ast");
    }
    expect(parser, FREYA_TOK_COLON,
           "':' after the macro or template signature");
    decl.body = collect_body_tokens(
        parser, &decl.body_count, decl.span,
        is_ast_macro ? "unterminated macro body; expected 'end'"
                     : "unterminated template body; expected 'end'");
    FREYA_VEC_PUSH(parser->arena, &program->macros, FreyaMacroDecl,
                   decl);
}

/* comptime function name(...): the declaration tokens are
   stored whole (without the comptime keyword) for the
   compile-time evaluator. */
static void parse_comptime_decl(Parser *parser,
                                FreyaProgram *program, int is_pub) {
    FreyaComptimeDecl decl;
    size_t start;
    size_t i;
    int depth = 0;
    FreyaToken *copy;
    memset(&decl, 0, sizeof decl);
    decl.is_pub = is_pub;
    advance(parser); /* comptime */
    if (!check(parser, FREYA_TOK_FUNCTION)) {
        error_at(parser, peek(parser)->span,
                 "'function' after 'comptime'");
        return;
    }
    start = parser->pos;
    decl.span = peek(parser)->span;
    /* Name is the identifier after function. */
    if (peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        decl.name = peek_at(parser, 1)->text;
    } else {
        error_at(parser, peek(parser)->span,
                 "a comptime function name");
        decl.name = "";
    }
    while (!check(parser, FREYA_TOK_EOF)) {
        if (token_opens_block(parser, parser->pos)) {
            depth++;
        } else if (check(parser, FREYA_TOK_END)) {
            depth--;
            advance(parser);
            if (depth == 0) {
                break;
            }
            continue;
        }
        advance(parser);
    }
    if (depth != 0) {
        error_at(parser, decl.span,
                 "unterminated comptime function; expected 'end'");
    }
    copy = (FreyaToken *)freya_arena_alloc(
        parser->arena,
        (parser->pos - start == 0 ? 1 : parser->pos - start) *
            sizeof *copy);
    for (i = start; i < parser->pos; i++) {
        copy[i - start] = parser->tokens[i];
    }
    decl.tokens = copy;
    decl.token_count = parser->pos - start;
    FREYA_VEC_PUSH(parser->arena, &program->comptime_functions,
                   FreyaComptimeDecl, decl);
}

/* Macro invocation in item position: name!(...) at top level
   expands to declarations. */
static void parse_item_macro(Parser *parser, FreyaProgram *program) {
    const FreyaToken *first = advance(parser);
    FreyaItemMacro item;
    memset(&item, 0, sizeof item);
    item.span = first->span;
    if (match(parser, FREYA_TOK_DOT)) {
        item.module_alias = first->text;
        item.name = expect(parser, FREYA_TOK_IDENT,
                           "a macro name after '.'")
                        ->text;
    } else {
        item.name = first->text;
    }
    expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
    item.tokens =
        collect_delimited(parser, &item.token_count, first->span);
    FREYA_VEC_PUSH(parser->arena, &program->item_macros,
                   FreyaItemMacro, item);
}

typedef struct {
    const char *name;
    FreyaTypeKind kind;
} BuiltinType;

static const BuiltinType BUILTIN_TYPES[] = {
    {"void", FREYA_TYPE_VOID},     {"int", FREYA_TYPE_INT},
    {"float", FREYA_TYPE_FLOAT},   {"bool", FREYA_TYPE_BOOL},
    {"string", FREYA_TYPE_STRING}, {"range", FREYA_TYPE_RANGE},
    {"i32", FREYA_TYPE_I32},       {"u32", FREYA_TYPE_U32},
    {"u64", FREYA_TYPE_U64},       {"f32", FREYA_TYPE_F32},
    {"char", FREYA_TYPE_CHAR},   {"ptr", FREYA_TYPE_PTR},
};

static FreyaType *parse_type(Parser *parser) {
    const FreyaToken *name;
    if (at_macro_invocation(parser)) {
        /* Macro invocation in type position: name!(...) expands
           to a type before checking. An array suffix may follow
           the invocation, as after any other type. */
        const FreyaToken *first = advance(parser);
        FreyaType *type = new_type(parser, FREYA_TYPE_MACRO,
                                   first->span);
        if (match(parser, FREYA_TOK_DOT)) {
            type->macro_module_alias = first->text;
            type->macro_name =
                expect(parser, FREYA_TOK_IDENT,
                       "a macro name after '.'")
                    ->text;
        } else {
            type->macro_name = first->text;
        }
        expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
        type->macro_tokens = collect_delimited(
            parser, &type->macro_token_count, first->span);
        while (check(parser, FREYA_TOK_LBRACKET)) {
            FreyaSpan array_span = advance(parser)->span;
            FreyaType *array;
            expect(parser, FREYA_TOK_RBRACKET,
                   "']' after '[' in array type");
            array = new_type(parser, FREYA_TYPE_ARRAY, array_span);
            array->elem = type;
            type = array;
        }
        return type;
    }
    if (check(parser, FREYA_TOK_LPAREN)) {
        FreyaType *type;
        FreyaSpan span = advance(parser)->span;
        skip_newlines(parser);
        parser->depth++;
        type = parse_type(parser);
        parser->depth--;
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            /* Tuple type (A, B); a one-element tuple is (A,). */
            FreyaType *tuple = new_type(parser, FREYA_TYPE_TUPLE, span);
            FREYA_VEC_PUSH(parser->arena, &tuple->params, FreyaType *,
                           type);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN)) {
                FreyaType *elem;
                parser->depth++;
                elem = parse_type(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &tuple->params, FreyaType *,
                               elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
            type = tuple;
        }
        skip_newlines(parser);
        expect(parser, FREYA_TOK_RPAREN, "')' after parenthesized type");
        while (check(parser, FREYA_TOK_LBRACKET)) {
            FreyaSpan array_span = advance(parser)->span;
            FreyaType *array;
            expect(parser, FREYA_TOK_RBRACKET,
                   "']' after '[' in array type");
            array = new_type(parser, FREYA_TYPE_ARRAY, array_span);
            array->elem = type;
            type = array;
        }
        return type;
    }
    if (check(parser, FREYA_TOK_FN)) {
        FreyaSpan span = advance(parser)->span;
        FreyaType *type = new_type(parser, FREYA_TYPE_FUNCTION, span);
        expect(parser, FREYA_TOK_LPAREN, "'(' after fn in a function type");
        skip_newlines(parser);
        if (!check(parser, FREYA_TOK_RPAREN)) {
            for (;;) {
                FreyaType *param;
                parser->depth++;
                param = parse_type(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &type->params, FreyaType *,
                               param);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
        }
        skip_newlines(parser);
        expect(parser, FREYA_TOK_RPAREN, "')' after function parameter types");
        expect(parser, FREYA_TOK_ARROW, "'->' before the function return type");
        parser->depth++;
        type->return_type = parse_type(parser);
        parser->depth--;
        while (check(parser, FREYA_TOK_LBRACKET)) {
            FreyaSpan array_span = advance(parser)->span;
            FreyaType *array;
            expect(parser, FREYA_TOK_RBRACKET, "']' after '[' in array type");
            array = new_type(parser, FREYA_TYPE_ARRAY, array_span);
            array->elem = type;
            type = array;
        }
        return type;
    }
    if (check(parser, FREYA_TOK_IDENT) &&
        strcmp(peek(parser)->text, "dyn") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        /* Trait object type: dyn Trait, dyn module.Trait<args>.
           dyn is contextual in type position, so a type named dyn
           still parses when no trait name follows. */
        FreyaSpan span = advance(parser)->span; /* dyn */
        const FreyaToken *trait = advance(parser);
        FreyaType *type = new_type(parser, FREYA_TYPE_DYN, span);
        type->struct_name = trait->text;
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            advance(parser); /* . */
            type->module_alias = trait->text;
            type->struct_name = advance(parser)->text;
        }
        if (match(parser, FREYA_TOK_LT)) {
            skip_newlines(parser);
            for (;;) {
                FreyaType *arg;
                parser->depth++;
                arg = parse_type(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &type->type_args,
                               FreyaType *, arg);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            expect_gt(parser);
        }
        while (check(parser, FREYA_TOK_LBRACKET)) {
            FreyaSpan array_span = advance(parser)->span;
            FreyaType *array;
            expect(parser, FREYA_TOK_RBRACKET,
                   "']' after '[' in array type");
            array = new_type(parser, FREYA_TYPE_ARRAY, array_span);
            array->elem = type;
            type = array;
        }
        return type;
    }
    name = expect(parser, FREYA_TOK_IDENT, "a type name");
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
    if (name->text != NULL &&
        (strcmp(name->text, "Map") == 0 ||
         strcmp(name->text, "Set") == 0) &&
        type->module_alias == NULL && check(parser, FREYA_TOK_LT)) {
        FreyaType *collection = new_type(
            parser,
            strcmp(name->text, "Map") == 0 ? FREYA_TYPE_MAP
                                           : FREYA_TYPE_SET,
            name->span);
        collection->struct_name = name->text;
        advance(parser);
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            parser->depth++;
            arg = parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &collection->type_args,
                           FreyaType *, arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
        skip_newlines(parser);
        expect_gt(parser);
        type = collection;
    } else if (name->text != NULL &&
        (strcmp(name->text, "Iterator") == 0 ||
         strcmp(name->text, "Callback") == 0 ||
         strcmp(name->text, "Future") == 0 ||
         strcmp(name->text, "Task") == 0 ||
         strcmp(name->text, "Channel") == 0 ||
         strcmp(name->text, "JoinHandle") == 0) &&
        type->module_alias == NULL && check(parser, FREYA_TOK_LT)) {
        FreyaTypeKind kind = strcmp(name->text, "Iterator") == 0
                                 ? FREYA_TYPE_ITERATOR
                             : strcmp(name->text, "Callback") == 0
                                 ? FREYA_TYPE_CALLBACK
                             : strcmp(name->text, "Future") == 0
                                 ? FREYA_TYPE_FUTURE
                             : strcmp(name->text, "Task") == 0
                                 ? FREYA_TYPE_TASK
                             : strcmp(name->text, "Channel") == 0
                                 ? FREYA_TYPE_CHANNEL
                                 : FREYA_TYPE_JOIN_HANDLE;
        FreyaType *iterator = new_type(parser, kind, name->span);
        advance(parser);
        skip_newlines(parser);
        parser->depth++;
        iterator->elem = parse_type(parser);
        parser->depth--;
        skip_newlines(parser);
        expect_gt(parser);
        type = iterator;
    } else if (check(parser, FREYA_TOK_LT)) {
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
        expect_gt(parser);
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
    int saved_pending_gt = parser->pending_gt;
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
    if (!parser->pending_gt && !check(parser, FREYA_TOK_GT) &&
        !check(parser, FREYA_TOK_SHR)) {
        parser->pos = saved_pos;
        parser->diags->items.count = saved_diags;
        parser->failed = saved_failed;
        parser->pending_gt = saved_pending_gt;
        return 0;
    }
    expect_gt(parser);
    if (parser->pending_gt ||
        (!check(parser, FREYA_TOK_LPAREN) &&
         !check(parser, FREYA_TOK_LBRACE) &&
         !check(parser, FREYA_TOK_COLONCOLON) &&
         !check(parser, FREYA_TOK_COMMA) &&
         !check(parser, FREYA_TOK_RPAREN) &&
         !check(parser, FREYA_TOK_RBRACE) &&
         !check(parser, FREYA_TOK_RBRACKET) &&
         !check(parser, FREYA_TOK_NEWLINE) &&
         !check(parser, FREYA_TOK_END) &&
         !check(parser, FREYA_TOK_EOF))) {
        parser->pos = saved_pos;
        parser->diags->items.count = saved_diags;
        parser->failed = saved_failed;
        parser->pending_gt = saved_pending_gt;
        return 0;
    }
    *out = args;
    return 1;
}

/* Parses a trait reference: Name, module.Name, or Name<type, ...>.
   Used for type parameter bounds and trait impl headers. */
static void parse_trait_ref(Parser *parser, FreyaBound *bound) {
    const FreyaToken *name =
        expect(parser, FREYA_TOK_IDENT, "a trait name");
    memset(bound, 0, sizeof *bound);
    bound->span = name->span;
    bound->trait_name = name->text;
    freya_vec_init(&bound->type_args, sizeof(FreyaType *));
    if (check(parser, FREYA_TOK_DOT) &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        const FreyaToken *member;
        advance(parser); /* . */
        member = advance(parser);
        bound->module_alias = name->text;
        bound->trait_name = member->text;
    }
    if (match(parser, FREYA_TOK_LT)) {
        skip_newlines(parser);
        for (;;) {
            FreyaType *arg;
            parser->depth++;
            arg = parse_type(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &bound->type_args, FreyaType *,
                           arg);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
        skip_newlines(parser);
        expect_gt(parser);
    }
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
        memset(&param, 0, sizeof param);
        param.name = name->text;
        param.span = name->span;
        freya_vec_init(&param.bounds, sizeof(FreyaBound));
        if (match(parser, FREYA_TOK_COLON)) {
            /* Bounds: T: Show + Iterator<int> */
            skip_newlines(parser);
            for (;;) {
                FreyaBound bound;
                parse_trait_ref(parser, &bound);
                FREYA_VEC_PUSH(parser->arena, &param.bounds, FreyaBound,
                               bound);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_PLUS)) {
                    break;
                }
                skip_newlines(parser);
            }
        }
        FREYA_VEC_PUSH(parser->arena, out, FreyaTypeParam, param);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    expect_gt(parser);
}


static FreyaExpr *parse_expr(Parser *parser);
static FreyaExpr *parse_binary(Parser *parser, int min_precedence);
static FreyaExpr *parse_conditional_no_range(Parser *parser);
static void parse_block(Parser *parser, FreyaVec *body);


/* Parses { k: v, ... } for Map or { x, ... } for Set into a
   collection literal whose text/type_args are already set. */
static FreyaExpr *parse_collection_literal_body(Parser *parser,
                                                FreyaExpr *expr) {
    int is_map = strcmp(expr->text, "Map") == 0;
    advance(parser); /* { */
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RBRACE)) {
        for (;;) {
            FreyaExpr *entry;
            parser->depth++;
            entry = parse_expr(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                           entry);
            skip_newlines(parser);
            if (is_map) {
                FreyaExpr *value;
                expect(parser, FREYA_TOK_COLON,
                       "':' between map key and value");
                skip_newlines(parser);
                parser->depth++;
                value = parse_expr(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                               value);
                skip_newlines(parser);
            }
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
            if (check(parser, FREYA_TOK_RBRACE)) break;
        }
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RBRACE, "'}'");
    return expr;
}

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


/* Parses ( [ name ":" ] expr { "," ... } ). Named arguments record
   the name in arg_names parallel to args (NULL for positional);
   the checker resolves them against the callee parameters. */
static void parse_call_args(Parser *parser, FreyaExpr *expr) {
    advance(parser); /* ( */
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaExpr *arg;
            const char *arg_name = NULL;
            if (check(parser, FREYA_TOK_IDENT) &&
                peek_at(parser, 1)->kind == FREYA_TOK_COLON) {
                arg_name = advance(parser)->text;
                advance(parser); /* : */
                skip_newlines(parser);
            }
            parser->depth++;
            arg = parse_expr(parser);
            parser->depth--;
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *, arg);
            FREYA_VEC_PUSH(parser->arena, &expr->arg_names, const char *,
                           arg_name);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) {
                break;
            }
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RPAREN, "')' after arguments");
}

static FreyaExpr *parse_enum_variant_tail(Parser *parser,
                                          const char *enum_name,
                                          const char *module_alias,
                                          FreyaVec type_args,
                                          FreyaSpan span) {
    const FreyaToken *variant;
    FreyaExpr *expr = new_expr(parser, FREYA_EXPR_ENUM_VARIANT, span);
    expect(parser, FREYA_TOK_COLONCOLON, "'::' before the variant name");
    variant = expect(parser, FREYA_TOK_IDENT, "a variant name");
    expr->text = variant->text;
    expr->resolved_name = enum_name;
    expr->module_alias = module_alias;
    expr->type_args = type_args;
    if (check(parser, FREYA_TOK_LPAREN)) {
        parse_call_args(parser, expr);
    }
    return expr;
}

static FreyaPattern *new_pattern(Parser *parser, FreyaPatternKind kind,
                                 FreyaSpan span) {
    FreyaPattern *pattern =
        (FreyaPattern *)freya_arena_alloc(parser->arena, sizeof *pattern);
    memset(pattern, 0, sizeof *pattern);
    pattern->kind = kind;
    pattern->span = span;
    pattern->variant_index = (size_t)-1;
    freya_vec_init(&pattern->fields, sizeof(FreyaPatternField));
    freya_vec_init(&pattern->elems, sizeof(FreyaPattern *));
    return pattern;
}

static FreyaPattern *parse_pattern(Parser *parser);

/* Like parse_pattern_int, also reporting the literal suffix kind
   and u64 magnitude. Range bounds use it so 1i32..5i32 is i32. */
static int parse_pattern_int_kind(Parser *parser, int64_t *out,
                                  uint64_t *uint_out,
                                  FreyaTypeKind *kind_out) {
    int negative = 0;
    const FreyaToken *token;
    if (check(parser, FREYA_TOK_MINUS) &&
        peek_at(parser, 1)->kind == FREYA_TOK_INT) {
        advance(parser);
        negative = 1;
    }
    if (!check(parser, FREYA_TOK_INT)) {
        return 0;
    }
    token = advance(parser);
    *kind_out = token->literal_kind;
    *uint_out = token->uint_value;
    *out = token->int_value;
    if (negative && *out != INT64_MIN) {
        *out = -*out;
    }
    return 1;
}

static FreyaPattern *parse_struct_pattern_fields(Parser *parser,
                                                 FreyaPattern *pattern) {
    expect(parser, FREYA_TOK_LBRACE, "'{' after the struct pattern name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_RBRACE) &&
           !check(parser, FREYA_TOK_EOF)) {
        if (match(parser, FREYA_TOK_DOTDOT)) {
            pattern->has_rest = 1;
            skip_newlines(parser);
            break;
        }
        {
            FreyaPatternField field;
            const FreyaToken *field_name =
                expect(parser, FREYA_TOK_IDENT, "a field name");
            memset(&field, 0, sizeof field);
            field.name = field_name->text;
            field.span = field_name->span;
            if (match(parser, FREYA_TOK_COLON)) {
                skip_newlines(parser);
                field.pattern = parse_pattern(parser);
            } else {
                /* Shorthand binds the field value. */
                field.pattern = new_pattern(parser, FREYA_PATTERN_BINDING,
                                            field_name->span);
                field.pattern->name = field_name->text;
            }
            FREYA_VEC_PUSH(parser->arena, &pattern->fields,
                           FreyaPatternField, field);
        }
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RBRACE, "'}' to close the struct pattern");
    return pattern;
}

static FreyaPattern *parse_pattern(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaPattern *pattern;
    if (at_macro_invocation(parser)) {
        /* Macro invocation in pattern position: name!(...)
           expands to a pattern before checking. */
        const FreyaToken *first = advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_MACRO,
                              first->span);
        if (match(parser, FREYA_TOK_DOT)) {
            pattern->module_alias = first->text;
            pattern->name =
                expect(parser, FREYA_TOK_IDENT,
                       "a macro name after '.'")
                    ->text;
        } else {
            pattern->name = first->text;
        }
        expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
        pattern->macro_tokens = collect_delimited(
            parser, &pattern->macro_token_count, first->span);
        return pattern;
    }
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        error_at(parser, token->span, "pattern is nested too deeply");
        advance(parser);
        return new_pattern(parser, FREYA_PATTERN_WILDCARD, token->span);
    }
    parser->depth++;
    switch (token->kind) {
    case FREYA_TOK_INT: {
        int64_t value;
        uint64_t uint_value;
        FreyaTypeKind kind;
        parse_pattern_int_kind(parser, &value, &uint_value, &kind);
        if (check(parser, FREYA_TOK_DOTDOT) ||
            check(parser, FREYA_TOK_DOTDOTEQ)) {
            uint64_t hi_uint;
            FreyaTypeKind hi_kind = kind;
            pattern = new_pattern(parser, FREYA_PATTERN_RANGE,
                                  token->span);
            pattern->literal_kind = kind;
            pattern->has_lo = 1;
            pattern->lo = value;
            pattern->inclusive =
                advance(parser)->kind == FREYA_TOK_DOTDOTEQ;
            pattern->has_hi = parse_pattern_int_kind(
                parser, &pattern->hi, &hi_uint, &hi_kind);
            if (pattern->has_hi && hi_kind != kind) {
                error_at(parser, token->span,
                         "range pattern bounds must have the same "
                         "integer type");
            }
            if (!pattern->has_hi && pattern->inclusive) {
                error_at(parser, peek(parser)->span,
                         "inclusive range pattern needs an upper bound");
            }
            break;
        }
        pattern = new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = kind;
        pattern->int_value = value;
        pattern->uint_value = uint_value;
        break;
    }
    case FREYA_TOK_FLOAT:
        advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = token->literal_kind;
        pattern->float_value = token->float_value;
        break;
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
        advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_BOOL;
        pattern->bool_value = token->kind == FREYA_TOK_TRUE;
        break;
    case FREYA_TOK_CHAR:
        advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_CHAR;
        pattern->int_value = token->int_value;
        break;
    case FREYA_TOK_STRING:
        advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_LITERAL, token->span);
        pattern->literal_kind = FREYA_TYPE_STRING;
        pattern->text = token->text;
        pattern->text_length = token->text_length;
        break;
    case FREYA_TOK_MINUS: {
        const FreyaToken *next = peek_at(parser, 1);
        if (next->kind == FREYA_TOK_INT) {
            int64_t value = 0;
            uint64_t uint_value = 0;
            FreyaTypeKind kind = FREYA_TYPE_INT;
            parse_pattern_int_kind(parser, &value, &uint_value, &kind);
            if (check(parser, FREYA_TOK_DOTDOT) ||
                check(parser, FREYA_TOK_DOTDOTEQ)) {
                uint64_t hi_uint;
                FreyaTypeKind hi_kind = kind;
                pattern = new_pattern(parser, FREYA_PATTERN_RANGE,
                                      token->span);
                pattern->literal_kind = kind;
                pattern->has_lo = 1;
                pattern->lo = value;
                pattern->inclusive =
                    advance(parser)->kind == FREYA_TOK_DOTDOTEQ;
                pattern->has_hi = parse_pattern_int_kind(
                    parser, &pattern->hi, &hi_uint, &hi_kind);
                if (pattern->has_hi && hi_kind != kind) {
                    error_at(parser, token->span,
                             "range pattern bounds must have the same "
                             "integer type");
                }
                if (!pattern->has_hi && pattern->inclusive) {
                    error_at(parser, peek(parser)->span,
                             "inclusive range pattern needs an upper "
                             "bound");
                }
                break;
            }
            pattern = new_pattern(parser, FREYA_PATTERN_LITERAL,
                                  token->span);
            pattern->literal_kind = kind;
            pattern->int_value = value;
            pattern->uint_value = uint_value;
            break;
        }
        if (next->kind == FREYA_TOK_FLOAT) {
            advance(parser);
            advance(parser);
            pattern = new_pattern(parser, FREYA_PATTERN_LITERAL,
                                  token->span);
            pattern->literal_kind = next->literal_kind;
            pattern->float_value = -next->float_value;
            break;
        }
        error_at(parser, token->span,
                 "expected a match pattern after '-'");
        advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_WILDCARD,
                              token->span);
        break;
    }
    case FREYA_TOK_DOTDOT:
    case FREYA_TOK_DOTDOTEQ:
        pattern = new_pattern(parser, FREYA_PATTERN_RANGE, token->span);
        pattern->inclusive = advance(parser)->kind == FREYA_TOK_DOTDOTEQ;
        {
            uint64_t hi_uint;
            pattern->has_hi = parse_pattern_int_kind(
                parser, &pattern->hi, &hi_uint, &pattern->literal_kind);
        }
        if (!pattern->has_hi) {
            error_at(parser, peek(parser)->span,
                     "range pattern needs an upper bound");
        }
        break;
    case FREYA_TOK_LPAREN: {
        FreyaPattern *first;
        advance(parser);
        skip_newlines(parser);
        first = parse_pattern(parser);
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            pattern = new_pattern(parser, FREYA_PATTERN_TUPLE,
                                  token->span);
            FREYA_VEC_PUSH(parser->arena, &pattern->elems,
                           FreyaPattern *, first);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaPattern *elem = parse_pattern(parser);
                FREYA_VEC_PUSH(parser->arena, &pattern->elems,
                               FreyaPattern *, elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RPAREN,
                   "')' to close the tuple pattern");
            break;
        }
        expect(parser, FREYA_TOK_RPAREN, "')' after the pattern");
        pattern = first;
        break;
    }
    case FREYA_TOK_IDENT: {
        const FreyaToken *name = advance(parser);
        if (name->text != NULL && strcmp(name->text, "_") == 0) {
            pattern = new_pattern(parser, FREYA_PATTERN_WILDCARD,
                                  name->span);
            break;
        }
        if (match(parser, FREYA_TOK_AT)) {
            pattern = new_pattern(parser, FREYA_PATTERN_AT, name->span);
            pattern->name = name->text;
            skip_newlines(parser);
            pattern->sub = parse_pattern(parser);
            break;
        }
        if (check(parser, FREYA_TOK_COLONCOLON)) {
            const FreyaToken *variant;
            advance(parser);
            variant = expect(parser, FREYA_TOK_IDENT, "a variant name");
            pattern = new_pattern(parser, FREYA_PATTERN_VARIANT,
                                  name->span);
            pattern->qualifier = name->text;
            pattern->name = variant->text;
            if (match(parser, FREYA_TOK_LPAREN)) {
                skip_newlines(parser);
                pattern->sub = parse_pattern(parser);
                skip_newlines(parser);
                expect(parser, FREYA_TOK_RPAREN,
                       "')' after the payload pattern");
            }
            break;
        }
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            peek_at(parser, 2)->kind == FREYA_TOK_COLONCOLON) {
            const FreyaToken *enum_name;
            const FreyaToken *variant;
            advance(parser); /* . */
            enum_name = advance(parser);
            advance(parser); /* :: */
            variant = expect(parser, FREYA_TOK_IDENT, "a variant name");
            pattern = new_pattern(parser, FREYA_PATTERN_VARIANT,
                                  name->span);
            pattern->module_alias = name->text;
            pattern->qualifier = enum_name->text;
            pattern->name = variant->text;
            if (match(parser, FREYA_TOK_LPAREN)) {
                skip_newlines(parser);
                pattern->sub = parse_pattern(parser);
                skip_newlines(parser);
                expect(parser, FREYA_TOK_RPAREN,
                       "')' after the payload pattern");
            }
            break;
        }
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            peek_at(parser, 2)->kind == FREYA_TOK_LBRACE) {
            const FreyaToken *struct_name;
            advance(parser); /* . */
            struct_name = advance(parser);
            pattern = new_pattern(parser, FREYA_PATTERN_STRUCT,
                                  name->span);
            pattern->module_alias = name->text;
            pattern->qualifier = struct_name->text;
            pattern->name = struct_name->text;
            parse_struct_pattern_fields(parser, pattern);
            break;
        }
        if (check(parser, FREYA_TOK_LBRACE)) {
            pattern = new_pattern(parser, FREYA_PATTERN_STRUCT,
                                  name->span);
            pattern->qualifier = name->text;
            pattern->name = name->text;
            parse_struct_pattern_fields(parser, pattern);
            break;
        }
        if (match(parser, FREYA_TOK_LPAREN)) {
            pattern = new_pattern(parser, FREYA_PATTERN_VARIANT,
                                  name->span);
            pattern->name = name->text;
            skip_newlines(parser);
            pattern->sub = parse_pattern(parser);
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RPAREN,
                   "')' after the payload pattern");
            break;
        }
        pattern = new_pattern(parser, FREYA_PATTERN_NAME, name->span);
        pattern->name = name->text;
        break;
    }
    default:
        error_at(parser, token->span, "expected a match pattern");
        advance(parser);
        pattern = new_pattern(parser, FREYA_PATTERN_WILDCARD,
                              token->span);
        break;
    }
    parser->depth--;
    return pattern;
}

static FreyaMatchArm parse_match_arm(Parser *parser, int is_expr) {
    FreyaMatchArm arm;
    memset(&arm, 0, sizeof arm);
    freya_vec_init(&arm.body, sizeof(FreyaStmt *));
    skip_newlines(parser);
    arm.pattern = parse_pattern(parser);
    arm.span = arm.pattern->span;
    if (match(parser, FREYA_TOK_IF)) {
        skip_newlines(parser);
        arm.guard = parse_expr(parser);
    }
    if (is_expr) {
        expect(parser, FREYA_TOK_FAT_ARROW, "'=>' after the match pattern");
        skip_newlines(parser);
        arm.value = parse_expr(parser);
    } else {
        expect(parser, FREYA_TOK_COLON, "':' after the match pattern");
        parse_block(parser, &arm.body);
        expect(parser, FREYA_TOK_END, "'end' to close the match arm");
    }
    return arm;
}

static FreyaExpr *parse_match_expr(Parser *parser, FreyaSpan span) {
    FreyaExpr *expr = new_expr(parser, FREYA_EXPR_MATCH, span);
    parser->no_struct_literal++;
    expr->left = parse_binary(parser, 1);
    parser->no_struct_literal--;
    expect(parser, FREYA_TOK_LBRACE, "'{' after the match value");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_RBRACE) &&
           !check(parser, FREYA_TOK_EOF)) {
        FreyaMatchArm arm = parse_match_arm(parser, 1);
        FREYA_VEC_PUSH(parser->arena, &expr->arms, FreyaMatchArm, arm);
        skip_newlines(parser);
        if (!match(parser, FREYA_TOK_COMMA)) {
            break;
        }
        skip_newlines(parser);
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RBRACE, "'}' to close the match expression");
    return expr;
}

static FreyaExpr *parse_lambda(Parser *parser, FreyaSpan span,
                               int is_generator, int is_async) {
    FreyaExpr *expr = new_expr(parser, FREYA_EXPR_LAMBDA, span);
    FreyaFunction *function =
        (FreyaFunction *)freya_arena_alloc(parser->arena, sizeof *function);
    memset(function, 0, sizeof *function);
    function->name = "<lambda>";
    function->span = span;
    function->is_lambda = 1;
    function->is_generator = is_generator;
    function->is_async = is_async;
    function->has_body = 1;
    freya_vec_init(&function->type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function->params, sizeof(FreyaParam));
    freya_vec_init(&function->captures, sizeof(FreyaCapture));
    freya_vec_init(&function->body, sizeof(FreyaStmt *));
    expr->lambda = function;
    expect(parser, FREYA_TOK_LPAREN, "'(' after fn");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaParam param;
            const FreyaToken *param_name;
            memset(&param, 0, sizeof param);
            param.is_var = match(parser, FREYA_TOK_VAR);
            param_name = expect(parser, FREYA_TOK_IDENT, "a parameter name");
            expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            param.type = parse_type(parser);
            if (check(parser, FREYA_TOK_ELLIPSIS) ||
                check(parser, FREYA_TOK_ASSIGN)) {
                error_at(parser, peek(parser)->span,
                         "lambda parameters cannot have default values "
                         "or be variadic; function values take every "
                         "argument explicitly");
                if (match(parser, FREYA_TOK_ASSIGN)) {
                    skip_newlines(parser);
                    parse_expr(parser);
                } else {
                    advance(parser);
                }
            }
            FREYA_VEC_PUSH(parser->arena, &function->params, FreyaParam, param);
            skip_newlines(parser);
            if (!match(parser, FREYA_TOK_COMMA)) break;
            skip_newlines(parser);
        }
    }
    skip_newlines(parser);
    expect(parser, FREYA_TOK_RPAREN, "')' after the parameters");
    expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
    function->return_type = parse_type(parser);
    if (match(parser, FREYA_TOK_FAT_ARROW)) {
        FreyaStmt *stmt = new_stmt(parser, FREYA_STMT_RETURN, span);
        if (is_generator) {
            error_at(parser, span,
                     "a generator lambda must use a block body "
                     "('generator fn(...) -> Iterator<T>:' ... 'end') "
                     "with yield statements");
        }
        if (is_async) {
            error_at(parser, span,
                     "an async lambda must use a block body "
                     "('async fn(...) -> Future<T>:' ... 'end') "
                     "with await expressions");
        }
        skip_newlines(parser);
        parser->depth++;
        stmt->expr = parse_expr(parser);
        parser->depth--;
        FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *, stmt);
    } else {
        expect(parser, FREYA_TOK_COLON, "':' or '=>' after the return type");
        parse_block(parser, &function->body);
        expect(parser, FREYA_TOK_END, "'end' to close the lambda");
    }
    return expr;
}

/* One format-spec number from digit text, clamped to INT_MAX.
   The checker rejects width and precision above 1000, so clamping
   preserves the diagnostic for every out-of-range value instead
   of overflowing int the way atoi did. */
static int parse_format_number(const char *text) {
    char *end = NULL;
    long value;
    errno = 0;
    value = strtol(text, &end, 10);
    if (errno == ERANGE || value > INT_MAX) {
        return INT_MAX;
    }
    if (end == text || value < 0) {
        return -1;
    }
    return (int)value;
}

static int clamp_format_value(int64_t value) {
    return value > INT_MAX ? INT_MAX : (int)value;
}

static FreyaExpr *parse_primary(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaExpr *expr;
    if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
        error_at(parser, token->span, "expression is nested too deeply");
        if (!check(parser, FREYA_TOK_EOF) &&
            !check(parser, FREYA_TOK_NEWLINE)) {
            advance(parser); /* guarantee recovery makes progress */
        }
        return new_expr(parser, FREYA_EXPR_INT, token->span);
    }
    switch (token->kind) {
    case FREYA_TOK_FN:
        advance(parser);
        return parse_lambda(parser, token->span, 0, 0);
    case FREYA_TOK_GENERATOR:
        advance(parser);
        expect(parser, FREYA_TOK_FN,
               "'fn' after 'generator' in a generator lambda");
        return parse_lambda(parser, token->span, 1, 0);
    case FREYA_TOK_ASYNC:
        advance(parser);
        expect(parser, FREYA_TOK_FN,
               "'fn' after 'async' in an async lambda");
        return parse_lambda(parser, token->span, 0, 1);
    case FREYA_TOK_MATCH:
        advance(parser);
        return parse_match_expr(parser, token->span);
    case FREYA_TOK_INT:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_INT, token->span);
        expr->int_value = token->int_value;
        expr->uint_value = token->uint_value;
        expr->literal_kind = token->literal_kind;
        return expr;
    case FREYA_TOK_FLOAT:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_FLOAT, token->span);
        expr->float_value = token->float_value;
        expr->literal_kind = token->literal_kind;
        return expr;
    case FREYA_TOK_TRUE:
    case FREYA_TOK_FALSE:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_BOOL, token->span);
        expr->bool_value = token->kind == FREYA_TOK_TRUE;
        return expr;
    case FREYA_TOK_CHAR:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_INT, token->span);
        expr->int_value = token->int_value;
        expr->literal_kind = FREYA_TYPE_CHAR;
        return expr;
    case FREYA_TOK_STRING:
        advance(parser);
        expr = new_expr(parser, FREYA_EXPR_STRING, token->span);
        expr->text = token->text;
        expr->text_length = token->text_length;
        return expr;
    case FREYA_TOK_INTERP_START: {
        expr = new_expr(parser, FREYA_EXPR_INTERPOLATE, token->span);
        for (;;) {
            const FreyaToken *chunk = advance(parser);
            FreyaInterpPart part;
            FreyaExpr *inner;
            part.text = chunk->text;
            part.length = chunk->text_length;
            part.format_width = -1;
            part.format_precision = -1;
            FREYA_VEC_PUSH(parser->arena, &expr->interp_parts,
                           FreyaInterpPart, part);
            if (chunk->kind == FREYA_TOK_INTERP_END) {
                break;
            }
            skip_newlines(parser);
            parser->depth++;
            inner = parse_expr(parser);
            parser->depth--;
            if (check(parser, FREYA_TOK_COLON)) {
                /* Format spec {expr:width}, {expr:width.precision},
                   or {expr:.precision}; stored on the chunk before
                   this expression. A colon inside a nested ternary
                   or match was consumed by parse_expr itself. */
                FreyaInterpPart *spec = (FreyaInterpPart *)freya_vec_get(
                    &expr->interp_parts, expr->interp_parts.count - 1);
                advance(parser); /* : */
                if (check(parser, FREYA_TOK_FLOAT) &&
                    peek(parser)->literal_kind == FREYA_TYPE_FLOAT) {
                    /* 8.2 lexes as one float token; split its text
                       into width and precision. */
                    const char *text = advance(parser)->text;
                    const char *dot = strchr(text, '.');
                    spec->format_width = parse_format_number(text);
                    spec->format_precision =
                        dot == NULL ? -1
                                    : parse_format_number(dot + 1);
                } else if (check(parser, FREYA_TOK_INT) &&
                           peek(parser)->literal_kind ==
                               FREYA_TYPE_INT) {
                    spec->format_width =
                        clamp_format_value(advance(parser)->int_value);
                }
                if (spec->format_precision < 0 &&
                    match(parser, FREYA_TOK_DOT)) {
                    if (check(parser, FREYA_TOK_INT) &&
                        peek(parser)->literal_kind ==
                            FREYA_TYPE_INT) {
                        spec->format_precision = clamp_format_value(
                            advance(parser)->int_value);
                    } else {
                        error_at(parser, peek(parser)->span,
                                 "format precision must be an integer");
                    }
                }
                if (spec->format_width < 0 &&
                    spec->format_precision < 0) {
                    error_at(parser, peek(parser)->span,
                             "format spec must be :width, "
                             ":width.precision, or :.precision");
                }
            }
            FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                           inner);
            skip_newlines(parser);
            if (!check(parser, FREYA_TOK_INTERP_MID) &&
                !check(parser, FREYA_TOK_INTERP_END)) {
                expect(parser, FREYA_TOK_INTERP_END,
                       "'}' to close the string interpolation");
                break;
            }
        }
        return expr;
    }
    case FREYA_TOK_LPAREN: {
        FreyaSpan span = advance(parser)->span;
        skip_newlines(parser);
        parser->depth++;
        expr = parse_expr(parser);
        parser->depth--;
        skip_newlines(parser);
        if (match(parser, FREYA_TOK_COMMA)) {
            /* Tuple literal (a, b); a one-element tuple is (a,). */
            FreyaExpr *tuple = new_expr(parser, FREYA_EXPR_TUPLE, span);
            FREYA_VEC_PUSH(parser->arena, &tuple->args, FreyaExpr *, expr);
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RPAREN)) {
                FreyaExpr *elem;
                parser->depth++;
                elem = parse_expr(parser);
                parser->depth--;
                FREYA_VEC_PUSH(parser->arena, &tuple->args, FreyaExpr *,
                               elem);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
            }
            expr = tuple;
        }
        skip_newlines(parser);
        expect(parser, FREYA_TOK_RPAREN, "')'");
        return expr;
    }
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
        if (at_macro_invocation(parser)) {
            return parse_macro_call_expr(parser);
        }
        advance(parser);
        if (strcmp(token->text, "Some") == 0 ||
            strcmp(token->text, "None") == 0 ||
            strcmp(token->text, "Ok") == 0 ||
            strcmp(token->text, "Err") == 0) {
            expr = new_expr(parser, FREYA_EXPR_ENUM_VARIANT, token->span);
            expr->text = token->text;
            expr->resolved_name =
                (strcmp(token->text, "Ok") == 0 ||
                 strcmp(token->text, "Err") == 0)
                    ? "Result"
                    : "Option";
            if (check(parser, FREYA_TOK_LT)) {
                FreyaVec type_args;
                if (try_parse_type_args(parser, &type_args)) {
                    expr->type_args = type_args;
                }
            }
            if (check(parser, FREYA_TOK_LPAREN)) {
                parse_call_args(parser, expr);
            }
            return expr;
        }
        if (check(parser, FREYA_TOK_COLONCOLON)) {
            FreyaVec empty;
            freya_vec_init(&empty, sizeof(FreyaType *));
            return parse_enum_variant_tail(parser, token->text, NULL,
                                           empty, token->span);
        }
        if (check(parser, FREYA_TOK_DOT) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
            peek_at(parser, 2)->kind == FREYA_TOK_COLONCOLON) {
            const FreyaToken *enum_name;
            FreyaVec empty;
            advance(parser); /* . */
            enum_name = advance(parser);
            freya_vec_init(&empty, sizeof(FreyaType *));
            return parse_enum_variant_tail(parser, enum_name->text,
                                           token->text, empty,
                                           token->span);
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            !parser->no_struct_literal) {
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
        /* Once the depth limit has fired, do not let postfix calls
           or indexing recurse further during error recovery: each
           remaining '(' would otherwise nest another
           parse_call_args chain and overflow the stack on hostile
           input such as thousands of open parentheses. */
        if (parser->depth > FREYA_MAX_EXPR_DEPTH) {
            return expr;
        }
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
                if (check(parser, FREYA_TOK_COLONCOLON)) {
                    expr = parse_enum_variant_tail(parser, callee, alias,
                                                   type_args, span);
                } else if (check(parser, FREYA_TOK_LBRACE)) {
                    int is_collection =
                        alias == NULL &&
                        (strcmp(callee, "Map") == 0 ||
                         strcmp(callee, "Set") == 0);
                    FreyaExpr *literal = new_expr(
                        parser,
                        is_collection
                            ? FREYA_EXPR_COLLECTION_LITERAL
                            : FREYA_EXPR_STRUCT_LITERAL,
                        span);
                    literal->text = callee;
                    literal->module_alias = alias;
                    literal->type_args = type_args;
                    expr = is_collection
                               ? parse_collection_literal_body(parser,
                                                               literal)
                               : parse_struct_literal_body(parser,
                                                           literal);
                } else if (!check(parser, FREYA_TOK_LPAREN)) {
                    FreyaExpr *reference =
                        new_expr(parser, FREYA_EXPR_FUNCTION_REF, span);
                    reference->text = callee;
                    reference->module_alias = alias;
                    reference->type_args = type_args;
                    expr = reference;
                } else if (expr->kind == FREYA_EXPR_FIELD) {
                    FreyaExpr *call =
                        new_expr(parser, FREYA_EXPR_METHOD_CALL, span);
                    call->left = expr->left;
                    call->text = callee;
                    call->type_args = type_args;
                    parse_call_args(parser, call);
                    expr = call;
                } else {
                    FreyaExpr *call =
                        new_expr(parser, FREYA_EXPR_CALL, span);
                    FreyaExpr *name_expr =
                        new_expr(parser, FREYA_EXPR_NAME, span);
                    name_expr->text = callee;
                    call->left = name_expr;
                    call->module_alias = alias;
                    call->type_args = type_args;
                    parse_call_args(parser, call);
                    expr = call;
                }
                continue;
            }
        }
        if (check(parser, FREYA_TOK_LBRACE) &&
            expr->kind == FREYA_EXPR_FIELD && expr->text != NULL &&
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
            if (expr->kind == FREYA_EXPR_FIELD && expr->text != NULL) {
                call->kind = FREYA_EXPR_METHOD_CALL;
                call->text = expr->text;
                call->left = expr->left;
            } else {
                call->left = expr;
            }
            parse_call_args(parser, call);
            expr = call;
            continue;
        }
        if (check(parser, FREYA_TOK_LBRACKET)) {
            FreyaExpr *index;
            advance(parser);
            skip_newlines(parser);
            if (match(parser, FREYA_TOK_DOTDOT)) {
                index = new_expr(parser, FREYA_EXPR_SLICE, expr->span);
                index->left = expr;
                skip_newlines(parser);
                if (!check(parser, FREYA_TOK_RBRACKET)) {
                    parser->depth++;
                    index->right = parse_conditional_no_range(parser);
                    parser->depth--;
                    index->has_end = 1;
                }
            } else {
                FreyaExpr *first;
                parser->depth++;
                first = parse_conditional_no_range(parser);
                parser->depth--;
                skip_newlines(parser);
                if (match(parser, FREYA_TOK_DOTDOT)) {
                    index = new_expr(parser, FREYA_EXPR_SLICE, expr->span);
                    index->left = expr;
                    FREYA_VEC_PUSH(parser->arena, &index->args,
                                   FreyaExpr *, first);
                    index->has_start = 1;
                    skip_newlines(parser);
                    if (!check(parser, FREYA_TOK_RBRACKET)) {
                        parser->depth++;
                        index->right = parse_conditional_no_range(parser);
                        parser->depth--;
                        index->has_end = 1;
                    }
                } else {
                    index = new_expr(parser, FREYA_EXPR_INDEX, expr->span);
                    index->left = expr;
                    index->right = first;
                }
            }
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RBRACKET, "']' after index");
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
            FreyaExpr *try_expr = new_expr(parser, FREYA_EXPR_TRY, span);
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
            access = new_expr(parser, FREYA_EXPR_FIELD, expr->span);
            access->left = expr;
            if (check(parser, FREYA_TOK_INT)) {
                /* Tuple index .0; text stays NULL, index in
                   variant_index. */
                field = advance(parser);
                if (field->int_value < 0) {
                    error_at(parser, field->span,
                             "tuple index must not be negative");
                }
                access->variant_index = (size_t)field->int_value;
            } else {
                field = expect(parser, FREYA_TOK_IDENT,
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

static FreyaExpr *parse_unary(Parser *parser);

/* Postfix with optional exponent. Exponent binds tighter than a
   leading unary sign, so -2 ** 2 is -(2 ** 2), and it is
   right-associative: 2 ** 3 ** 2 is 2 ** (3 ** 2). The exponent
   itself may carry a sign: 2 ** -2. */
static FreyaExpr *parse_power(Parser *parser) {
    FreyaExpr *expr = parse_postfix(parser);
    if (check(parser, FREYA_TOK_STARSTAR)) {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *binary = new_expr(parser, FREYA_EXPR_BINARY, span);
        skip_newlines(parser);
        binary->op = FREYA_OP_POW;
        binary->left = expr;
        parser->depth++;
        binary->right = parse_unary(parser);
        parser->depth--;
        return binary;
    }
    return expr;
}

static FreyaExpr *parse_unary(Parser *parser) {
    if (check(parser, FREYA_TOK_AWAIT) ||
        check(parser, FREYA_TOK_UNSAFE)) {
        /* await binds like a unary operator: await f() + 1 is
           (await f()) + 1, and await (a + b) awaits the sum.
           unsafe marks the FFI boundary at the call site:
           unsafe labs(-5). */
        const FreyaToken *token = advance(parser);
        FreyaExpr *expr = new_expr(
            parser,
            token->kind == FREYA_TOK_AWAIT ? FREYA_EXPR_AWAIT
                                           : FREYA_EXPR_UNSAFE,
            token->span);
        parser->depth++;
        expr->left = parse_unary(parser);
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
        FreyaExpr *expr = new_expr(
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
        FreyaExpr *expr = new_expr(parser, FREYA_EXPR_UNARY, token->span);
        expr->op = token->kind == FREYA_TOK_MINUS   ? FREYA_OP_NEG
                   : token->kind == FREYA_TOK_PLUS  ? FREYA_OP_POS
                   : token->kind == FREYA_TOK_TILDE ? FREYA_OP_BIT_NOT
                                                    : FREYA_OP_NOT;
        parser->depth++;
        expr->left = token->kind == FREYA_TOK_NOT
                         ? parse_unary(parser)
                         : (check(parser, FREYA_TOK_MINUS) ||
                                    check(parser, FREYA_TOK_PLUS) ||
                                    check(parser, FREYA_TOK_TILDE)
                                ? parse_unary(parser)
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

static FreyaExpr *parse_binary(Parser *parser, int min_precedence) {
    FreyaExpr *left = parse_unary(parser);
    for (;;) {
        const BinaryOp *op = find_binary_op(peek(parser)->kind);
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
            right = parse_binary(parser, 6);
            parser->depth--;
            range = new_expr(parser, FREYA_EXPR_RANGE, span);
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
        right = parse_binary(parser, precedence + 1);
        parser->depth--;
        binary = new_expr(parser, FREYA_EXPR_BINARY, span);
        binary->op = actual_op;
        binary->left = left;
        binary->right = right;
        left = binary;
    }
    return left;
}

static FreyaExpr *parse_range(Parser *parser) {
    return parse_binary(parser, 1);
}

static FreyaExpr *parse_conditional_no_range(Parser *parser) {
    FreyaExpr *left;
    parser->no_range++;
    left = parse_binary(parser, 1);
    parser->no_range--;
    if (match(parser, FREYA_TOK_QUESTION)) {
        FreyaExpr *expr = new_expr(parser, FREYA_EXPR_TERNARY, left->span);
        expr->left = left;
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       parse_conditional_no_range(parser));
        parser->depth--;
        skip_newlines(parser);
        expect(parser, FREYA_TOK_COLON, "':' in the conditional expression");
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       parse_conditional_no_range(parser));
        parser->depth--;
        return expr;
    }
    return left;
}

static FreyaExpr *parse_expr(Parser *parser) {
    FreyaExpr *left = parse_range(parser);
    if (match(parser, FREYA_TOK_QUESTION)) {
        FreyaExpr *expr = new_expr(parser, FREYA_EXPR_TERNARY, left->span);
        expr->left = left;
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       parse_expr(parser));
        parser->depth--;
        skip_newlines(parser);
        expect(parser, FREYA_TOK_COLON, "':' in the conditional expression");
        skip_newlines(parser);
        parser->depth++;
        FREYA_VEC_PUSH(parser->arena, &expr->args, FreyaExpr *,
                       parse_expr(parser));
        parser->depth--;
        return expr;
    }
    return left;
}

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
        error_at(parser, expr->span,
                 "the left side of an assignment must be a "
                 "variable, field, or element");
    }
}

static FreyaStmt *make_compound(Parser *parser, FreyaExpr *target,
                                FreyaOp op, FreyaExpr *value,
                                FreyaSpan span) {
    FreyaStmt *stmt = new_stmt(parser, FREYA_STMT_ASSIGN, span);
    check_assign_target(parser, target);
    stmt->target = target;
    stmt->expr = value;
    stmt->op = op;
    stmt->is_compound = 1;
    return stmt;
}

static FreyaExpr *int_literal(Parser *parser, int64_t value,
                              FreyaSpan span) {
    FreyaExpr *expr = new_expr(parser, FREYA_EXPR_INT, span);
    expr->int_value = value;
    return expr;
}

static FreyaStmt *parse_stmt(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaStmt *stmt;
    if (at_macro_invocation(parser)) {
        return parse_macro_call_stmt(parser);
    }
    switch (token->kind) {
    case FREYA_TOK_LET:
    case FREYA_TOK_VAR: {
        const FreyaToken *name;
        advance(parser);
        stmt = new_stmt(parser,
                        token->kind == FREYA_TOK_LET ? FREYA_STMT_LET
                                                     : FREYA_STMT_VAR,
                        token->span);
        if (match(parser, FREYA_TOK_LPAREN)) {
            /* Destructuring: let (a: int, _: string) = tuple */
            skip_newlines(parser);
            for (;;) {
                const FreyaToken *binding_name =
                    expect(parser, FREYA_TOK_IDENT,
                           "a binding name or '_' in destructuring");
                FreyaBinding binding;
                memset(&binding, 0, sizeof binding);
                binding.span = binding_name->span;
                if (binding_name->text != NULL &&
                    strcmp(binding_name->text, "_") != 0) {
                    binding.name = binding_name->text;
                    expect(parser, FREYA_TOK_COLON,
                           "':' after the binding name");
                    binding.type = parse_type(parser);
                }
                FREYA_VEC_PUSH(parser->arena, &stmt->bindings,
                               FreyaBinding, binding);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) break;
                skip_newlines(parser);
                if (check(parser, FREYA_TOK_RPAREN)) break;
            }
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RPAREN,
                   "')' after destructuring bindings");
            expect(parser, FREYA_TOK_ASSIGN, "'=' before the initializer");
            skip_newlines(parser);
            stmt->expr = parse_expr(parser);
            expect_statement_end(parser);
            return stmt;
        }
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
        expect(parser, FREYA_TOK_COLON, "':' after the iterable");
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
    case FREYA_TOK_YIELD:
        advance(parser);
        stmt = new_stmt(parser, FREYA_STMT_YIELD, token->span);
        stmt->expr = parse_expr(parser);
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
    case FREYA_TOK_MATCH: {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *scrutinee;
        parser->no_struct_literal++;
        scrutinee = parse_binary(parser, 1);
        parser->no_struct_literal--;
        if (match(parser, FREYA_TOK_COLON)) {
            stmt = new_stmt(parser, FREYA_STMT_MATCH, span);
            stmt->expr = scrutinee;
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_END) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaMatchArm arm = parse_match_arm(parser, 0);
                FREYA_VEC_PUSH(parser->arena, &stmt->arms, FreyaMatchArm,
                               arm);
                skip_newlines(parser);
                if (parser->failed) {
                    break;
                }
            }
            expect(parser, FREYA_TOK_END, "'end' to close the match");
            expect_statement_end(parser);
            return stmt;
        }
        /* Expression form used as a statement. */
        {
            FreyaExpr *expr = new_expr(parser, FREYA_EXPR_MATCH, span);
            expr->left = scrutinee;
            expect(parser, FREYA_TOK_LBRACE,
                   "'{' or ':' after the match value");
            skip_newlines(parser);
            while (!check(parser, FREYA_TOK_RBRACE) &&
                   !check(parser, FREYA_TOK_EOF)) {
                FreyaMatchArm arm = parse_match_arm(parser, 1);
                FREYA_VEC_PUSH(parser->arena, &expr->arms, FreyaMatchArm,
                               arm);
                skip_newlines(parser);
                if (!match(parser, FREYA_TOK_COMMA)) {
                    break;
                }
                skip_newlines(parser);
            }
            skip_newlines(parser);
            expect(parser, FREYA_TOK_RBRACE,
                   "'}' to close the match expression");
            stmt = new_stmt(parser, FREYA_STMT_EXPR, span);
            stmt->expr = expr;
            expect_statement_end(parser);
            return stmt;
        }
    }
    case FREYA_TOK_PLUSPLUS:
    case FREYA_TOK_MINUSMINUS: {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *target = parse_postfix(parser);
        stmt = make_compound(
            parser, target,
            token->kind == FREYA_TOK_PLUSPLUS ? FREYA_OP_ADD : FREYA_OP_SUB,
            int_literal(parser, 1, span), span);
        expect_statement_end(parser);
        return stmt;
    }
    default: {
        FreyaExpr *expr = parse_expr(parser);
        FreyaOp compound;
        if (compound_op(peek(parser)->kind, &compound)) {
            FreyaSpan span = advance(parser)->span;
            skip_newlines(parser);
            stmt = make_compound(parser, expr, compound,
                                 parse_expr(parser), span);
            expect_statement_end(parser);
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
            expect_statement_end(parser);
            return stmt;
        }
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
    expect(parser, FREYA_TOK_LPAREN, "'(' after the parameter list opener");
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
                expect(parser, FREYA_TOK_IDENT, "a parameter name");
            expect(parser, FREYA_TOK_COLON, "':' after the parameter name");
            param.name = param_name->text;
            param.span = param_name->span;
            param.type = parse_type(parser);
            if (match(parser, FREYA_TOK_ELLIPSIS)) {
                param.is_variadic = 1;
            }
            if (match(parser, FREYA_TOK_ASSIGN)) {
                skip_newlines(parser);
                parser->depth++;
                param.default_value = parse_expr(parser);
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
    expect(parser, FREYA_TOK_RPAREN, "')' after the parameters");
}

static void parse_function_into(Parser *parser, FreyaVec *out,
                                int is_pub, int allow_signature_only,
                                int is_generator, int is_async) {
    FreyaSpan span = advance(parser)->span; /* function */
    const FreyaToken *name =
        expect(parser, FREYA_TOK_IDENT, "a function name");
    FreyaFunction function;
    memset(&function, 0, sizeof function);
    function.name = name->text;
    function.span = span;
    function.is_pub = is_pub;
    function.is_generator = is_generator;
    function.is_async = is_async;
    function.has_body = 1;
    parse_type_params(parser, &function.type_params);
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.captures, sizeof(FreyaCapture));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    parse_params(parser, &function.params);
    expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
    function.return_type = parse_type(parser);
    if (allow_signature_only && !check(parser, FREYA_TOK_COLON)) {
        /* Trait method signature without a default body. */
        function.has_body = 0;
    } else {
        expect(parser, FREYA_TOK_COLON, "':' after the return type");
        parse_block(parser, &function.body);
        expect(parser, FREYA_TOK_END, "'end' to close the function");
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
                        0, is_async);
    return 1;
}

/* unsafe extern function name(params) -> type from "library"
   symbol "c_name"
   The declaration is the named unsafe boundary: the signature is
   trusted, never verified against the C library, and every call
   site must be written inside an unsafe expression. There is no
   body; the library is loaded lazily at the first call. */
static void parse_extern_function(Parser *parser, FreyaProgram *program,
                                  int is_pub) {
    FreyaSpan span = advance(parser)->span; /* unsafe */
    const FreyaToken *name;
    const FreyaToken *library;
    const FreyaToken *symbol;
    FreyaFunction function;
    expect(parser, FREYA_TOK_EXTERN, "'extern' after 'unsafe'");
    expect(parser, FREYA_TOK_FUNCTION,
           "'function' after 'unsafe extern'");
    name = expect(parser, FREYA_TOK_IDENT, "a function name");
    memset(&function, 0, sizeof function);
    function.name = name->text;
    function.span = span;
    function.is_pub = is_pub;
    function.is_extern = 1;
    function.has_body = 0;
    freya_vec_init(&function.type_params, sizeof(FreyaTypeParam));
    freya_vec_init(&function.params, sizeof(FreyaParam));
    freya_vec_init(&function.captures, sizeof(FreyaCapture));
    freya_vec_init(&function.body, sizeof(FreyaStmt *));
    parse_params_variadic(parser, &function.params,
                          &function.is_extern_variadic);
    expect(parser, FREYA_TOK_ARROW, "'->' before the return type");
    function.return_type = parse_type(parser);
    if (!(check(parser, FREYA_TOK_IDENT) &&
          strcmp(peek(parser)->text, "from") == 0)) {
        error_at(parser, peek(parser)->span,
                 "expected 'from' and a library name after the "
                 "extern return type, as in from \"c\" symbol "
                 "\"labs\"");
    } else {
        advance(parser);
    }
    library = expect(parser, FREYA_TOK_STRING,
                     "a library name string after 'from'");
    function.extern_library = library->text;
    if (!(check(parser, FREYA_TOK_IDENT) &&
          strcmp(peek(parser)->text, "symbol") == 0)) {
        error_at(parser, peek(parser)->span,
                 "expected 'symbol' and a C symbol name after the "
                 "extern library");
    } else {
        advance(parser);
    }
    symbol = expect(parser, FREYA_TOK_STRING,
                    "a C symbol name string after 'symbol'");
    function.extern_symbol = symbol->text;
    FREYA_VEC_PUSH(parser->arena, &program->functions, FreyaFunction,
                   function);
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
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "a struct name");
    FreyaStructDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_repr_c = is_repr_c;
    parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    expect(parser, FREYA_TOK_COLON, "':' after the struct name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *field_name =
            expect(parser, FREYA_TOK_IDENT, "a field name");
        FreyaStructField field;
        expect(parser, FREYA_TOK_COLON, "':' after the field name");
        memset(&field, 0, sizeof field);
        field.name = field_name->text;
        field.span = field_name->span;
        field.type = parse_type(parser);
        field.is_pub = 1;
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


static void parse_enum(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span; /* enum */
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "an enum name");
    FreyaEnumDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.variants, sizeof(FreyaEnumVariant));
    expect(parser, FREYA_TOK_COLON, "':' after the enum name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        const FreyaToken *variant_name =
            expect(parser, FREYA_TOK_IDENT, "a variant name");
        FreyaEnumVariant variant;
        memset(&variant, 0, sizeof variant);
        variant.name = variant_name->text;
        variant.span = variant_name->span;
        if (match(parser, FREYA_TOK_LPAREN)) {
            variant.payload = parse_type(parser);
            expect(parser, FREYA_TOK_RPAREN,
                   "')' after the variant payload type");
        }
        FREYA_VEC_PUSH(parser->arena, &decl.variants, FreyaEnumVariant,
                       variant);
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the variant declaration");
            break;
        }
        if (parser->failed) {
            break;
        }
    }
    expect(parser, FREYA_TOK_END, "'end' to close the enum declaration");
    FREYA_VEC_PUSH(parser->arena, &program->enums, FreyaEnumDecl, decl);
}

static void parse_trait(Parser *parser, FreyaProgram *program,
                        int is_pub) {
    FreyaSpan span = advance(parser)->span; /* trait */
    const FreyaToken *name =
        expect(parser, FREYA_TOK_IDENT, "a trait name");
    FreyaTraitDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.supertraits, sizeof(FreyaBound));
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    expect(parser, FREYA_TOK_COLON, "':' after the trait name");
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Supertraits: trait Named: Show + Eq: -- trait references
           separated by '+' and closed by a second ':'. Speculative:
           anything else rolls back to the body, which diagnoses a
           stray identifier as a non-function member. */
        size_t saved_pos = parser->pos;
        size_t saved_diags = parser->diags->items.count;
        int saved_failed = parser->failed;
        int saved_pending_gt = parser->pending_gt;
        FreyaVec supers;
        freya_vec_init(&supers, sizeof(FreyaBound));
        for (;;) {
            FreyaBound bound;
            parse_trait_ref(parser, &bound);
            FREYA_VEC_PUSH(parser->arena, &supers, FreyaBound, bound);
            if (!match(parser, FREYA_TOK_PLUS)) {
                break;
            }
        }
        if (!parser->failed && check(parser, FREYA_TOK_COLON)) {
            advance(parser); /* ':' closing the supertrait list */
            decl.supertraits = supers;
        } else {
            parser->pos = saved_pos;
            parser->diags->items.count = saved_diags;
            parser->failed = saved_failed;
            parser->pending_gt = saved_pending_gt;
        }
    }
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int method_pub = match(parser, FREYA_TOK_PUB);
        if (!parse_method_into(parser, &decl.methods, method_pub,
                               1)) {
            error_at(parser, peek(parser)->span,
                     "a trait block may contain only function declarations");
            break;
        }
        skip_newlines(parser);
        if (parser->failed) {
            break;
        }
    }
    expect(parser, FREYA_TOK_END, "'end' to close the trait declaration");
    FREYA_VEC_PUSH(parser->arena, &program->traits, FreyaTraitDecl, decl);
}

static void parse_impl(Parser *parser, FreyaProgram *program) {
    FreyaSpan span = advance(parser)->span; /* impl */
    FreyaImplDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.span = span;
    parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.trait_args, sizeof(FreyaType *));
    if (check(parser, FREYA_TOK_IDENT)) {
        /* Speculatively parse a trait reference; commit only when
           'for' follows, so impl Box<int>: stays an inherent impl. */
        size_t saved_pos = parser->pos;
        size_t saved_diags = parser->diags->items.count;
        int saved_failed = parser->failed;
        int saved_pending_gt = parser->pending_gt;
        FreyaBound bound;
        parse_trait_ref(parser, &bound);
        if (!parser->failed && check(parser, FREYA_TOK_FOR)) {
            advance(parser); /* for */
            decl.trait_name = bound.trait_name;
            decl.trait_module_alias = bound.module_alias;
            decl.trait_args = bound.type_args;
            decl.receiver = parse_type(parser);
        } else {
            parser->pos = saved_pos;
            parser->diags->items.count = saved_diags;
            parser->failed = saved_failed;
            parser->pending_gt = saved_pending_gt;
            decl.receiver = parse_type(parser);
        }
    } else {
        decl.receiver = parse_type(parser);
    }
    freya_vec_init(&decl.methods, sizeof(FreyaFunction));
    expect(parser, FREYA_TOK_COLON, "':' after the impl receiver type");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
        int is_pub = match(parser, FREYA_TOK_PUB);
        if (!parse_method_into(parser, &decl.methods, is_pub, 0)) {
            error_at(parser, peek(parser)->span,
                     "an impl block may contain only function declarations");
            break;
        }
        skip_newlines(parser);
        if (parser->failed) {
            break;
        }
    }
    expect(parser, FREYA_TOK_END, "'end' to close the impl block");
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
    FreyaType *type = new_type(parser, FREYA_TYPE_STRUCT, span);
    size_t i;
    type->struct_name = decl->name;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = new_type(parser, FREYA_TYPE_STRUCT, param->span);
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
static void finish_constructor(Parser *parser, FreyaFunction *function,
                               const FreyaStructDecl *decl) {
    FreyaExpr *literal = new_expr(parser, FREYA_EXPR_STRUCT_LITERAL,
                                  function->span);
    FreyaStmt *prologue = new_stmt(parser, FREYA_STMT_VAR, function->span);
    FreyaStmt *epilogue =
        new_stmt(parser, FREYA_STMT_RETURN, function->span);
    FreyaExpr *self_name = new_expr(parser, FREYA_EXPR_NAME, function->span);
    FreyaVec body;
    size_t i;
    literal->text = decl->name;
    literal->is_constructor_literal = 1;
    for (i = 0; i < decl->type_params.count; i++) {
        const FreyaTypeParam *param =
            (const FreyaTypeParam *)freya_vec_get(&decl->type_params, i);
        FreyaType *arg = new_type(parser, FREYA_TYPE_STRUCT, param->span);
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
                    new_expr(parser, FREYA_EXPR_NAME, param->span);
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
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "a class name");
    FreyaStructDecl decl;
    FreyaImplDecl impl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text;
    decl.span = span;
    decl.is_pub = is_pub;
    decl.is_class = 1;
    parse_type_params(parser, &decl.type_params);
    freya_vec_init(&decl.fields, sizeof(FreyaStructField));
    memset(&impl, 0, sizeof impl);
    impl.span = span;
    impl.is_class_body = 1;
    impl.type_params = clone_type_params(parser, &decl.type_params);
    freya_vec_init(&impl.trait_args, sizeof(FreyaType *));
    freya_vec_init(&impl.methods, sizeof(FreyaFunction));
    impl.receiver = class_self_type(parser, &decl, span);
    expect(parser, FREYA_TOK_COLON, "':' after the class name");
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
                    new_type(parser, FREYA_TYPE_VOID, member_span);
            } else {
                FreyaParam self_param;
                function.name = prop_name->text;
                expect(parser, FREYA_TOK_COLON,
                       "':' after the property name");
                function.return_type = parse_type(parser);
                memset(&self_param, 0, sizeof self_param);
                self_param.name = "self";
                self_param.span = member_span;
                self_param.type =
                    class_self_type(parser, &decl, member_span);
                FREYA_VEC_PUSH(parser->arena, &function.params,
                               FreyaParam, self_param);
            }
            rewrite_self_signature(parser, &function, &decl);
            expect(parser, FREYA_TOK_COLON,
                   "':' after the property declaration");
            parse_block(parser, &function.body);
            expect(parser, FREYA_TOK_END,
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
                parse_block(parser, &function.body);
                expect(parser, FREYA_TOK_END,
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
            expect(parser, FREYA_TOK_COLON, "':' after the field name");
            field.name = field_name->text;
            field.span = field_name->span;
            field.type = parse_type(parser);
            field.is_pub = member_pub;
            rewrite_self_type(parser, field.type, &decl);
            FREYA_VEC_PUSH(parser->arena, &decl.fields, FreyaStructField,
                           field);
        } else {
            error_at(parser, peek(parser)->span,
                     "a class body may contain fields, methods, "
                     "static methods, properties, and a constructor");
            break;
        }
        if (check(parser, FREYA_TOK_NEWLINE)) {
            skip_newlines(parser);
        } else if (!check(parser, FREYA_TOK_END)) {
            expect(parser, FREYA_TOK_NEWLINE,
                   "a newline after the class member");
            break;
        }
        if (parser->failed) {
            break;
        }
    }
    expect(parser, FREYA_TOK_END, "'end' to close the class declaration");
    {
        size_t i;
        for (i = 0; i < impl.methods.count; i++) {
            FreyaFunction *method =
                (FreyaFunction *)freya_vec_get(&impl.methods, i);
            if (method->is_constructor) {
                finish_constructor(parser, method, &decl);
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


static void parse_use(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span; /* use */
    const FreyaToken *alias =
        expect(parser, FREYA_TOK_IDENT, "a module alias after 'use'");
    const FreyaToken *name;
    FreyaUse use;
    expect(parser, FREYA_TOK_DOT, "'.' after the module alias in 'use'");
    name = expect(parser, FREYA_TOK_IDENT,
                  "a declaration name after '.' in 'use'");
    use.module_alias = alias->text;
    use.name = name->text;
    use.as_name = name->text;
    use.span = span;
    use.is_pub = is_pub;
    if (match(parser, FREYA_TOK_AS)) {
        use.as_name =
            expect(parser, FREYA_TOK_IDENT, "a name after 'as'")->text;
    }
    FREYA_VEC_PUSH(parser->arena, &program->uses, FreyaUse, use);
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    } else if (!check(parser, FREYA_TOK_EOF)) {
        expect(parser, FREYA_TOK_NEWLINE,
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
    function.return_type = new_type(parser, FREYA_TYPE_VOID, span);
    if (kind == 0) {
        const FreyaToken *name =
            expect(parser, FREYA_TOK_STRING, "a test name string");
        function.test_name = name->text;
        if (check(parser, FREYA_TOK_IDENT) &&
            strcmp(peek(parser)->text, "skip") == 0) {
            advance(parser);
            function.test_skip = 1;
        }
    }
    expect(parser, FREYA_TOK_COLON,
           kind == 0 ? "':' after the test name"
                     : "':' after the setup/teardown block header");
    parse_block(parser, &function.body);
    expect(parser, FREYA_TOK_END, "'end' to close the test block");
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
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "a type alias name");
    FreyaAliasDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    expect(parser, FREYA_TOK_ASSIGN, "'=' after the type alias name");
    decl.type = parse_type(parser);
    FREYA_VEC_PUSH(parser->arena, &program->aliases, FreyaAliasDecl, decl);
}
static void parse_const(Parser *parser, FreyaProgram *program, int is_pub) {
    FreyaSpan span = advance(parser)->span;
    const FreyaToken *name = expect(parser, FREYA_TOK_IDENT, "a constant name");
    FreyaConstDecl decl;
    memset(&decl, 0, sizeof decl);
    decl.name = name->text; decl.span = span; decl.is_pub = is_pub;
    expect(parser, FREYA_TOK_COLON, "':' after the constant name");
    decl.type = parse_type(parser);
    expect(parser, FREYA_TOK_ASSIGN, "'=' before the constant value");
    skip_newlines(parser);
    decl.value = parse_expr(parser);
    FREYA_VEC_PUSH(parser->arena, &program->constants, FreyaConstDecl, decl);
}

/* Builtin operator and iterator traits, declared synthetically in
   every module like Option; the loader keeps one copy. Signatures
   use Self for the implementing type. */
static FreyaType *builtin_named_type(Parser *parser, const char *name) {
    FreyaType *type = new_type(parser, FREYA_TYPE_STRUCT,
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
                      new_type(parser, FREYA_TYPE_BOOL,
                               freya_span_make(0, 0, 1, 1)));
    add_builtin_trait(parser, program, "Ord", NULL, "cmp", 0, 1,
                      new_type(parser, FREYA_TYPE_INT,
                               freya_span_make(0, 0, 1, 1)));
    /* Hash is a marker bound for map keys and set elements. The
       hash method is not callable; hashing is builtin for the
       hashable types and user impls are rejected. */
    add_builtin_trait(parser, program, "Hash", NULL, "hash", 0, 0,
                      new_type(parser, FREYA_TYPE_U64,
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
    parser.depth = 0;
    parser.pending_gt = 0;
    parser.no_struct_literal = 0;
    parser.no_range = 0;
    parser.test_count = 0;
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
        payload = new_type(&parser, FREYA_TYPE_STRUCT, param.span);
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
            payload = new_type(&parser, FREYA_TYPE_STRUCT, param.span);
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
                type = new_type(&parser, FREYA_TYPE_STRUCT, param.span);
                type->struct_name = params[i];
                field.name = fields[i]; field.span = param.span; field.type = type;
                field.is_pub = 1;
                FREYA_VEC_PUSH(arena, &pair.fields, FreyaStructField, field);
            }
        }
        FREYA_VEC_PUSH(arena, &result.program.structs, FreyaStructDecl, pair);
    }
    {
        /* Builtin JsonValue for std.json_parse/json_stringify:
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
                variant.payload = new_type(&parser, FREYA_TYPE_BOOL,
                                           variant.span);
            } else if (i == 2) {
                variant.payload = new_type(&parser, FREYA_TYPE_FLOAT,
                                           variant.span);
            } else if (i == 3) {
                variant.payload = new_type(&parser, FREYA_TYPE_STRING,
                                           variant.span);
            } else if (i == 4) {
                FreyaType *elem = builtin_named_type(&parser,
                                                     "JsonValue");
                variant.payload = new_type(&parser, FREYA_TYPE_ARRAY,
                                           variant.span);
                variant.payload->elem = elem;
            } else if (i == 5) {
                FreyaType *map = new_type(&parser, FREYA_TYPE_MAP,
                                          variant.span);
                map->struct_name = "Map";
                FREYA_VEC_PUSH(arena, &map->type_args, FreyaType *,
                               new_type(&parser, FREYA_TYPE_STRING,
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
    while (!check(&parser, FREYA_TOK_EOF)) {
        int is_pub = match(&parser, FREYA_TOK_PUB);
        int test_kind = 0;
        if (check(&parser, FREYA_TOK_GENERATOR)) {
            advance(&parser);
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                error_at(&parser, peek(&parser)->span,
                         "'function' after 'generator' in a generator "
                         "function declaration");
                parser.failed = 1;
                break;
            }
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 1, 0);
        } else if (check(&parser, FREYA_TOK_ASYNC)) {
            advance(&parser);
            if (!check(&parser, FREYA_TOK_FUNCTION)) {
                error_at(&parser, peek(&parser)->span,
                         "'function' after 'async' in an async "
                         "function declaration");
                parser.failed = 1;
                break;
            }
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, 1);
        } else if (check(&parser, FREYA_TOK_UNSAFE)) {
            parse_extern_function(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_FUNCTION)) {
            parse_function_into(&parser, &result.program.functions,
                                is_pub, 0, 0, 0);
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
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "macro_rules") == 0) {
            parse_macro_decl(&parser, &result.program, is_pub);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "template") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_LPAREN) {
            parse_template_decl(&parser, &result.program, is_pub, 0);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "macro") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_IDENT &&
                   peek_at(&parser, 2)->kind == FREYA_TOK_LPAREN) {
            parse_template_decl(&parser, &result.program, is_pub, 1);
        } else if (check(&parser, FREYA_TOK_IDENT) &&
                   strcmp(peek(&parser)->text, "comptime") == 0 &&
                   peek_at(&parser, 1)->kind == FREYA_TOK_FUNCTION) {
            parse_comptime_decl(&parser, &result.program, is_pub);
        } else if (!is_pub && at_macro_invocation(&parser)) {
            parse_item_macro(&parser, &result.program);
        } else {
            if (!parser.failed) {
                freya_diag_add(
                    arena, diags, peek(&parser)->span,
                    "expected an import, use, function, struct, class, enum, trait, type, const, test, setup, teardown, macro, template, or "
                    "impl declaration, found %s",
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
    expr = parse_expr(&parser);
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
    type = parse_type(&parser);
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
        FreyaStmt *stmt = parse_stmt(&parser);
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
    *stmt_out = parse_stmt(&parser);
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
    pattern = parse_pattern(&parser);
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
