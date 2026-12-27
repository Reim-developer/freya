#include "parser/internal.h"
#include "parser/macro_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Macro, template, and comptime declarations: token-slice
   capture, never expansion (see parser_macro_decl.c note in
   internal.h). */
/* Declarative macros (macro_rules). A declaration stores each
   rule's matcher and transcriber as token slices; an invocation
   stores its argument tokens. Neither is expanded here: the
   loader first qualifies names across modules, then
   freya_expand_macros (src/parser/macro.c) matches token trees
   and parses the transcribed tokens. Expansion is therefore
   structural, never textual, and a macro may be invoked before
   its declaration in the same module. */

static int is_open_delimiter(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACE ||
           kind == FREYA_TOK_ARRAY;
}

static FreyaTokenKind close_delimiter(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN ? FREYA_TOK_RPAREN : FREYA_TOK_RBRACE;
}

static int token_opens_block(const Parser *parser, size_t pos) {
    const FreyaToken *token = &parser->tokens[pos];
    /* The kind word of a named closing form ('END FUNCTION
       name') opens nothing. */
    if (pos > 0 && parser->tokens[pos - 1].kind == FREYA_TOK_END) {
        return 0;
    }
    switch (token->kind) {
    case FREYA_TOK_ANNOTATIONS:
        return 1;
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_IMPLEMENT:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_IF:
    case FREYA_TOK_WHILE:
    case FREYA_TOK_FOR:
    case FREYA_TOK_MATCH:
        return 1;
    case FREYA_TOK_ARRAY:
        /* ARRAY OF T is a type; ARRAY ... END is a literal. */
        return !(pos + 1 < parser->count &&
                 parser->tokens[pos + 1].kind == FREYA_TOK_OF);
    case FREYA_TOK_IDENT:
        if (token->text == NULL) {
            return 0;
        }
        if (strcmp(token->text, "CLASS") == 0 ||
            strcmp(token->text, "MACRO_RULES") == 0 ||
            strcmp(token->text, "ANNOTATION") == 0 ||
            strcmp(token->text, "CONSTRUCTOR") == 0 ||
            strcmp(token->text, "PROPERTY") == 0) {
            return 1;
        }
        /* template/macro/comptime declarations and quote_block /
           quote_item forms open an end block when followed by a
           name or colon. */
        if ((strcmp(token->text, "TEMPLATE") == 0 ||
             strcmp(token->text, "MACRO") == 0 ||
             strcmp(token->text, "COMPTIME") == 0) &&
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
        /* A select header and each case/default arm open a
           block closed by its own end. */
        if ((strcmp(token->text, "SELECT") == 0 ||
             strcmp(token->text, "DEFAULT") == 0) &&
            pos + 1 < parser->count &&
            parser->tokens[pos + 1].kind == FREYA_TOK_COLON) {
            return 1;
        }
        if (strcmp(token->text, "CASE") == 0 &&
            (pos == 0 ||
             parser->tokens[pos - 1].kind == FREYA_TOK_NEWLINE ||
             parser->tokens[pos - 1].kind == FREYA_TOK_COLON ||
             parser->tokens[pos - 1].kind == FREYA_TOK_LBRACE)) {
            /* CASE pattern THEN expression has no END; a
               CASE arm ending in a colon opens a block. */
            size_t ahead;
            int nested = 0;
            for (ahead = pos + 1; ahead < parser->count; ahead++) {
                FreyaTokenKind ahead_kind =
                    parser->tokens[ahead].kind;
                if (ahead_kind == FREYA_TOK_LPAREN ||
                    ahead_kind == FREYA_TOK_LBRACE) {
                    nested++;
                } else if (ahead_kind == FREYA_TOK_RPAREN ||
                           ahead_kind == FREYA_TOK_RBRACE) {
                    nested--;
                } else if (nested == 0 &&
                           ahead_kind == FREYA_TOK_THEN) {
                    return 0;
                } else if (nested == 0 &&
                           ahead_kind == FREYA_TOK_COLON) {
                    return 1;
                } else if (nested == 0 &&
                           (ahead_kind == FREYA_TOK_NEWLINE ||
                            ahead_kind == FREYA_TOK_EOF)) {
                    return 0;
                }
            }
            return 0;
        }
        if ((strcmp(token->text, "TEST") == 0 ||
             strcmp(token->text, "SETUP") == 0 ||
             strcmp(token->text, "TEARDOWN") == 0) &&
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


/* Consumes a balanced delimiter group starting at the current
   token and returns the tokens inside it, copied to the arena.
   Newlines are kept: they separate statements in a transcriber
   or a stmt fragment. The matcher skips them, so layout never
   affects matching. */
const FreyaToken *freya_parser_collect_delimited(Parser *parser,
                                           size_t *count_out,
                                           FreyaSpan span) {
    FreyaTokenKind open = peek(parser)->kind;
    FreyaTokenKind close = close_delimiter(open);
    size_t start;
    size_t depth = 0;
    size_t block_depth = 0;
    size_t i;
    size_t kept = 0;
    FreyaToken *copy;
    advance(parser); /* open */
    start = parser->pos;
    while (!check(parser, FREYA_TOK_EOF)) {
        FreyaTokenKind kind = peek(parser)->kind;
        if (kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACE) {
            depth++;
        } else if (kind == FREYA_TOK_RPAREN ||
                   kind == FREYA_TOK_RBRACE) {
            if (depth == 0) {
                if (kind != close) {
                    freya_parser_error_at(parser, peek(parser)->span,
                        FREYA_DIAG_PARSE_UNEXPECTED,
                             "mismatched delimiter in macro tokens");
                }
                break;
            }
            depth--;
        } else if (kind == FREYA_TOK_END) {
            if (block_depth == 0) {
                freya_parser_error_at(parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_UNEXPECTED,
                         "mismatched delimiter in macro tokens");
                break;
            }
            block_depth--;
        } else if (token_opens_block(parser, parser->pos)) {
            block_depth++;
        }
        advance(parser);
    }
    if (check(parser, FREYA_TOK_EOF)) {
        freya_parser_error_at(parser, span,
            FREYA_DIAG_LEX_UNTERMINATED, "unterminated macro token group");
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

/* name!(...), alias::name!(...), or the full path
   std::macros::name!(...) ahead of the cursor. The removed
   alias.name!(...) form is also recognized so the parser can
   name the new form in a diagnostic. */
int freya_parser_at_macro_invocation(const Parser *parser) {
    size_t ahead = 1;
    if (!check(parser, FREYA_TOK_IDENT)) {
        return 0;
    }
    while ((peek_at(parser, ahead)->kind == FREYA_TOK_COLONCOLON ||
            peek_at(parser, ahead)->kind == FREYA_TOK_DOT) &&
           peek_at(parser, ahead + 1)->kind == FREYA_TOK_IDENT) {
        ahead += 2;
    }
    return peek_at(parser, ahead)->kind == FREYA_TOK_BANG &&
           is_open_delimiter(peek_at(parser, ahead + 1)->kind);
}

/* Consumes the qualifier chain of a macro invocation when one
   is present, diagnosing the removed dot form. The qualifier
   is every segment before the macro name. Returns 1 when the
   invocation was qualified. */
static int parse_macro_qualifier(Parser *parser,
                                 const FreyaToken *first,
                                 const char **alias_out,
                                 const char **name_out) {
    FreyaQualifiedName qualified;
    size_t count;
    freya_parser_qualified_init(&qualified);
    freya_parser_qualified_push(parser, &qualified, first->text);
    while ((check(parser, FREYA_TOK_COLONCOLON) ||
            check(parser, FREYA_TOK_DOT)) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        int dotted = check(parser, FREYA_TOK_DOT);
        const FreyaToken *member;
        advance(parser); /* :: or . */
        member = advance(parser);
        if (dotted) {
            freya_parser_error_module_dot(
                parser, first->span,
                freya_parser_qualified_segment(
                    &qualified,
                    freya_parser_qualified_count(&qualified) - 1),
                member->text);
        }
        freya_parser_qualified_push(parser, &qualified,
                                    member->text);
    }
    count = freya_parser_qualified_count(&qualified);
    *alias_out =
        freya_parser_qualified_join(parser, &qualified, count - 1);
    *name_out = freya_parser_qualified_segment(&qualified, count - 1);
    return count > 1;
}

FreyaExpr *freya_parser_parse_macro_call_expr(Parser *parser) {
    const FreyaToken *first = advance(parser); /* name or alias */
    FreyaExpr *expr = freya_parser_new_expr(parser, FREYA_EXPR_MACRO_CALL,
                               first->span);
    parse_macro_qualifier(parser, first, &expr->module_alias,
                          &expr->text);
    freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
    expr->macro_tokens =
        freya_parser_collect_delimited(parser, &expr->macro_token_count,
                          first->span);
    return expr;
}

FreyaStmt *freya_parser_parse_macro_call_stmt(Parser *parser) {
    const FreyaToken *first = advance(parser);
    FreyaStmt *stmt = freya_parser_new_stmt(parser, FREYA_STMT_MACRO_CALL,
                               first->span);
    parse_macro_qualifier(parser, first,
                          &stmt->macro_module_alias, &stmt->name);
    freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
    stmt->macro_tokens =
        freya_parser_collect_delimited(parser, &stmt->macro_token_count,
                          first->span);
    freya_parser_expect_statement_end(parser);
    return stmt;
}

/* macro_rules! name:
       (matcher) => { transcriber }
       (matcher) => { transcriber }
   end
   Rules are separated by commas or newlines. The matcher
   delimiter may be (), [], or {}; the transcriber delimiter
   likewise. */
void freya_parser_parse_macro_decl(Parser *parser, FreyaProgram *program,
                             int is_pub) {
    FreyaMacroDecl decl;
    const FreyaToken *name;
    memset(&decl, 0, sizeof decl);
    decl.is_pub = is_pub;
    decl.kind = FREYA_MACRO_RULES;
    freya_vec_init(&decl.params, sizeof(FreyaMacroParam));
    freya_vec_init(&decl.comptime_helpers, sizeof(FreyaComptimeDecl));
    advance(parser); /* macro_rules */
    freya_parser_expect(parser, FREYA_TOK_BANG, "'!' after macro_rules");
    name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a macro name");
    decl.name = name->text;
    decl.span = name->span;
    freya_vec_init(&decl.rules, sizeof(FreyaMacroRule));
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the macro name");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) &&
           !check(parser, FREYA_TOK_EOF)) {
        FreyaMacroRule rule;
        memset(&rule, 0, sizeof rule);
        rule.span = peek(parser)->span;
        if (!is_open_delimiter(peek(parser)->kind)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_EXPECTED,
                     "expected a macro rule matcher in () or {}");
            break;
        }
        rule.matcher =
            freya_parser_collect_delimited(parser, &rule.matcher_count, rule.span);
        skip_newlines(parser);
        freya_parser_expect(parser, FREYA_TOK_THEN,
               "'THEN' between a macro matcher and transcriber");
        skip_newlines(parser);
        if (!is_open_delimiter(peek(parser)->kind)) {
            freya_parser_error_at(parser, peek(parser)->span,
                FREYA_DIAG_PARSE_EXPECTED,
                     "expected a macro transcriber in () or {}");
            break;
        }
        rule.transcriber = freya_parser_collect_delimited(
            parser, &rule.transcriber_count, rule.span);
        FREYA_VEC_PUSH(parser->arena, &decl.rules, FreyaMacroRule,
                       rule);
        skip_newlines(parser);
        match(parser, FREYA_TOK_COMMA);
        skip_newlines(parser);
        if (parser->suppress) {
            freya_parser_synchronize_line(parser);
        }
    }
    if (decl.rules.count == 0 && !parser->failed) {
        freya_parser_error_at(parser, decl.span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
                 "macro_rules declaration has no rules");
    }
    freya_parser_expect_named_end(parser, "MACRO_RULES", decl.name,
                                  decl.span);
    FREYA_VEC_PUSH(parser->arena, &program->macros, FreyaMacroDecl,
                   decl);
}


/* Templates, AST macros, and comptime functions (after Nim).
 *
 *   template name(x: expr, y: integer, rest: expr...) returns integer:
 *       body statements; return gives the value
 *   end
 *   macro name(node: ast) returns ast:
 *       body statements running at compile time; return an Ast
 *   end
 *   comptime function helper(x: integer) returns integer:
 *       body statements, callable only from AST macros
 *   end
 *
 * template, macro, and comptime are contextual: they introduce
 * a declaration only in declaration position in these forms and
 * remain ordinary identifiers elsewhere. The body is stored as
 * a token slice; expansion (src/parser/macro.c) substitutes
 * template parameters and the compile-time evaluator
 * (src/comptime/macro_eval.c) runs AST macro bodies. */

/* Whether the token at pos opens a block closed by end. The
   body collector counts these against end tokens; every end in
   a well-formed body closes exactly one opener. */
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
        freya_parser_error_at(parser, span, FREYA_DIAG_PARSE_UNEXPECTED, what);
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
    FragKind kind;
    return freya_macro_frag_kind(text, &kind);
}

/* Parses (name: kind-or-type, ...) for a template or AST macro.
   For an AST macro every parameter must be ast or ast... . */
static void parse_macro_params(Parser *parser, FreyaMacroDecl *decl,
                               int is_ast_macro) {
    freya_parser_expect(parser, FREYA_TOK_LPAREN,
           "'(' after the macro or template name");
    skip_newlines(parser);
    if (!check(parser, FREYA_TOK_RPAREN)) {
        for (;;) {
            FreyaMacroParam param;
            const FreyaToken *name;
            memset(&param, 0, sizeof param);
            name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                          "a parameter name");
            param.name = name->text;
            param.span = name->span;
            freya_parser_expect(parser, FREYA_TOK_COLON,
                   "':' after the parameter name");
            skip_newlines(parser);
            if (is_ast_macro) {
                const FreyaToken *kind = freya_parser_expect(
                    parser, FREYA_TOK_IDENT,
                    "'ast' as the macro parameter type");
                if (kind->text == NULL ||
                    strcmp(kind->text, "AST") != 0) {
                    freya_parser_error_at(parser, kind->span,
                        FREYA_DIAG_PARSE_INVALID_DECLARATION,
                             "AST macro parameters have type ast; "
                             "typed values belong in a template");
                }
                param.fragment_kind = "AST";
            } else if (check(parser, FREYA_TOK_IDENT) &&
                       peek(parser)->text != NULL &&
                       is_fragment_kind(peek(parser)->text) &&
                       peek_at(parser, 1)->kind != FREYA_TOK_DOT &&
                       peek_at(parser, 1)->kind != FREYA_TOK_LT &&
                       peek_at(parser, 1)->kind !=
                           FREYA_TOK_LBRACKET) {
                param.fragment_kind = advance(parser)->text;
            } else {
                param.type = freya_parser_parse_type(parser);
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
    freya_parser_expect(parser, FREYA_TOK_RPAREN,
           "')' after the parameter list");
    {
        size_t i;
        for (i = 0; i + 1 < decl->params.count; i++) {
            const FreyaMacroParam *param =
                (const FreyaMacroParam *)freya_vec_get(
                    &decl->params, i);
            if (param->is_variadic) {
                freya_parser_error_at(parser, param->span,
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
                         "only the last parameter may be variadic "
                         "(...)");
            }
        }
    }
}

void freya_parser_parse_template_decl(Parser *parser,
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
    name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                  is_ast_macro ? "a macro name" : "a template name");
    decl.name = name->text;
    decl.span = name->span;
    parse_macro_params(parser, &decl, is_ast_macro);
    if (match_word(parser, "RETURNS")) {
        if (is_ast_macro) {
            const FreyaToken *ret = freya_parser_expect(
                parser, FREYA_TOK_IDENT,
                "'ast' as the macro return type");
            if (ret->text == NULL || strcmp(ret->text, "AST") != 0) {
                freya_parser_error_at(parser, ret->span,
                    FREYA_DIAG_PARSE_INVALID_DECLARATION,
                         "an AST macro returns ast");
            }
        } else {
            decl.return_type = freya_parser_parse_type(parser);
        }
    } else if (is_ast_macro) {
        freya_parser_error_at(parser, name->span,
            FREYA_DIAG_PARSE_INVALID_DECLARATION,
                 "an AST macro declares returns ast");
    }
    freya_parser_expect(parser, FREYA_TOK_COLON,
           "':' after the macro or template signature");
    decl.body = collect_body_tokens(
        parser, &decl.body_count, decl.span,
        is_ast_macro ? "unterminated macro body; expected 'END'"
                     : "unterminated template body; expected 'END'");
    FREYA_VEC_PUSH(parser->arena, &program->macros, FreyaMacroDecl,
                   decl);
}

/* comptime function name(...): the declaration tokens are
   stored whole (without the comptime keyword) for the
   compile-time evaluator. */
void freya_parser_parse_comptime_decl(Parser *parser,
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
        freya_parser_error_at(parser, peek(parser)->span,
            FREYA_DIAG_PARSE_EXPECTED,
                 "'FUNCTION' after 'COMPTIME'");
        return;
    }
    start = parser->pos;
    decl.span = peek(parser)->span;
    /* Name is the identifier after function. */
    if (peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
        decl.name = peek_at(parser, 1)->text;
    } else {
        freya_parser_error_at(parser, peek(parser)->span,
            FREYA_DIAG_PARSE_UNEXPECTED,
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
                /* The closing 'END FUNCTION name' belongs to
                   the stored declaration tokens. */
                if (check(parser, FREYA_TOK_FUNCTION)) {
                    advance(parser);
                    if (check(parser, FREYA_TOK_IDENT)) {
                        advance(parser);
                    }
                }
                break;
            }
            continue;
        }
        advance(parser);
    }
    if (depth != 0) {
        freya_parser_error_at(parser, decl.span, FREYA_DIAG_LEX_UNTERMINATED,
                 "unterminated comptime function; expected 'END'");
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
void freya_parser_parse_item_macro(Parser *parser, FreyaProgram *program) {
    const FreyaToken *first = advance(parser);
    FreyaItemMacro item;
    memset(&item, 0, sizeof item);
    item.span = first->span;
    parse_macro_qualifier(parser, first, &item.module_alias,
                          &item.name);
    freya_parser_expect(parser, FREYA_TOK_BANG, "'!' in a macro invocation");
    item.tokens =
        freya_parser_collect_delimited(parser, &item.token_count, first->span);
    FREYA_VEC_PUSH(parser->arena, &program->item_macros,
                   FreyaItemMacro, item);
}

