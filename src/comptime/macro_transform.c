#include "comptime/macro_internal.h"

#include <stdlib.h>
#include <string.h>

/* Quote transform over a macro body: quote, quote_type,
 * quote_pattern, quote_block, and quote_item forms become
 * Ast construction tokens, with unquotes spliced. */

static int ident_is(const FreyaToken *token, const char *name) {
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, name) == 0;
}

static int token_opens_block(const FreyaToken *tokens, size_t count,
                             size_t i) {
    const FreyaToken *token = &tokens[i];
    switch (token->kind) {
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_IMPLEMENT:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_IF:
    case FREYA_TOK_WHILE:
    case FREYA_TOK_FOR:
    case FREYA_TOK_MATCH:
    case FREYA_TOK_GENERATOR:
        return 1;
    case FREYA_TOK_FN: {
        /* The removed fn(...) -> T: lambda spelling opens; a
           function type does not end in a colon at this
           nesting. */
        int depth = 0;
        size_t j;
        for (j = i + 1; j < count; j++) {
            if (tokens[j].kind == FREYA_TOK_LPAREN ||
                tokens[j].kind == FREYA_TOK_LBRACKET ||
                tokens[j].kind == FREYA_TOK_LT) {
                depth++;
            } else if (tokens[j].kind == FREYA_TOK_RPAREN ||
                       tokens[j].kind == FREYA_TOK_RBRACKET ||
                       tokens[j].kind == FREYA_TOK_GT) {
                depth--;
                if (depth == 0 && tokens[j].kind == FREYA_TOK_RPAREN) {
                    size_t k = j + 1;
                    if (k < count &&
                        tokens[k].kind == FREYA_TOK_ARROW) {
                        k++;
                        while (k < count &&
                               tokens[k].kind != FREYA_TOK_COLON &&
                               tokens[k].kind != FREYA_TOK_NEWLINE) {
                            k++;
                        }
                    }
                    return k < count &&
                           tokens[k].kind == FREYA_TOK_COLON;
                }
            } else if (tokens[j].kind == FREYA_TOK_NEWLINE &&
                       depth == 0) {
                return 0;
            }
        }
        return 0;
    }
    default:
        break;
    }
    if (token->kind == FREYA_TOK_IDENT) {
        /* A select header and each case/default arm open a
           block closed by its own end. */
        if ((ident_is(token, "select") ||
             ident_is(token, "default")) &&
            i + 1 < count &&
            tokens[i + 1].kind == FREYA_TOK_COLON) {
            return 1;
        }
        if (ident_is(token, "case") &&
            (i == 0 || tokens[i - 1].kind == FREYA_TOK_NEWLINE ||
             tokens[i - 1].kind == FREYA_TOK_COLON)) {
            return 1;
        }
        static const char *const openers[] = {
            "class", "template", "macro", "comptime", "quote_block",
            "quote_item", "test", "setup", "teardown",
        };
        size_t k;
        for (k = 0; k < sizeof openers / sizeof openers[0]; k++) {
            if (ident_is(token, openers[k])) {
                /* test/setup/teardown only open as declarations:
                   followed by a string or a colon. */
                if (k >= 6) {
                    return i + 1 < count &&
                           (tokens[i + 1].kind == FREYA_TOK_STRING ||
                            tokens[i + 1].kind == FREYA_TOK_COLON);
                }
                return 1;
            }
        }
    }
    return 0;
}

/* Transforms quote forms in a macro body to Ast construction
   tokens. Returns 0 with a message on malformed quote use. */
int freya_macro_transform_body(FreyaArena *arena, const FreyaToken *body,
                          size_t body_count, TokenVec *out,
                          char *message, size_t message_capacity,
                          FreyaSpan *error_span) {
    size_t i = 0;
    while (i < body_count) {
        const FreyaToken *token = &body[i];
        if (token->kind == FREYA_TOK_DOLLAR) {
            snprintf(message, message_capacity,
                     "unquote outside a quote form");
            *error_span = token->span;
            return 0;
        }
        if ((ident_is(token, "quote") ||
             ident_is(token, "quote_type") ||
             ident_is(token, "quote_pattern")) &&
            i + 1 < body_count &&
            body[i + 1].kind == FREYA_TOK_LPAREN &&
            !(i > 0 && body[i - 1].kind == FREYA_TOK_DOT)) {
            int depth = 0;
            size_t j = i + 1;
            size_t inner_start = i + 2;
            size_t inner_end;
            for (; j < body_count; j++) {
                if (body[j].kind == FREYA_TOK_LPAREN) {
                    depth++;
                } else if (body[j].kind == FREYA_TOK_RPAREN) {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                }
            }
            if (j >= body_count) {
                snprintf(message, message_capacity,
                         "unterminated quote form");
                *error_span = token->span;
                return 0;
            }
            inner_end = j;
            if (ident_is(token, "quote")) {
                /* Replace unquotes with placeholders, parse,
                   and emit structured construction when the
                   form supports it. */
                TokenVec inner = {NULL, 0, 0, 0, {0}};
                const FreyaToken *unquotes[64];
                size_t unquote_counts[64];
                size_t unquote_count = 0;
                size_t k = inner_start;
                FreyaDiagList scratch;
                FreyaExpr *expr;
                QuoteEmit quote;
                while (k < inner_end) {
                    if (body[k].kind == FREYA_TOK_DOLLAR &&
                        k + 1 < inner_end &&
                        (body[k + 1].kind == FREYA_TOK_LPAREN ||
                         body[k + 1].kind == FREYA_TOK_IDENT)) {
                        char name_buffer[40];
                        if (unquote_count >= 64) {
                            snprintf(message, message_capacity,
                                     "too many unquotes in one "
                                     "quote (limit 64)");
                            *error_span = token->span;
                            free(inner.tokens);
                            return 0;
                        }
                        if (body[k + 1].kind == FREYA_TOK_IDENT) {
                            unquotes[unquote_count] = &body[k + 1];
                            unquote_counts[unquote_count] = 1;
                            k += 2;
                        } else {
                            int udepth = 0;
                            size_t m = k + 1;
                            for (; m < inner_end; m++) {
                                if (body[m].kind ==
                                    FREYA_TOK_LPAREN) {
                                    udepth++;
                                } else if (body[m].kind ==
                                           FREYA_TOK_RPAREN) {
                                    udepth--;
                                    if (udepth == 0) {
                                        break;
                                    }
                                }
                            }
                            unquotes[unquote_count] = &body[k + 2];
                            unquote_counts[unquote_count] =
                                m - (k + 2);
                            k = m + 1;
                        }
                        snprintf(name_buffer, sizeof name_buffer,
                                 "__freya_unquote_%zu",
                                 unquote_count);
                        unquote_count++;
                        freya_macro_tv_ident(&inner,
                                 freya_arena_strdup(arena,
                                                    name_buffer),
                                 token->span);
                    } else {
                        freya_macro_tv_push(&inner, body[k]);
                        k++;
                    }
                }
                freya_diag_init(&scratch);
                expr = freya_parse_expr_tokens(arena, inner.tokens,
                                               inner.count,
                                               &scratch);
                if (expr != NULL && freya_macro_expr_supported(expr)) {
                    memset(&quote, 0, sizeof quote);
                    quote.arena = arena;
                    quote.unquotes = unquotes;
                    quote.unquote_counts = unquote_counts;
                    quote.unquote_count = unquote_count;
                    freya_macro_emit_expr_ast(&quote, out, expr);
                    if (quote.failed) {
                        snprintf(message, message_capacity, "%s",
                                 quote.message);
                        *error_span = token->span;
                        free(inner.tokens);
                        return 0;
                    }
                } else if (unquote_count > 0) {
                    snprintf(message, message_capacity,
                             "quote expression form is not "
                             "structured; use quote_block for "
                             "statements or build the node with "
                             "ast_* constructors");
                    *error_span = token->span;
                    free(inner.tokens);
                    return 0;
                } else {
                    freya_macro_emit_tokens_ast(arena, out, &body[inner_start],
                                    inner_end - inner_start,
                                    "tokens", token->span);
                }
                free(inner.tokens);
            } else {
                freya_macro_emit_tokens_ast(
                    arena, out, &body[inner_start],
                    inner_end - inner_start,
                    ident_is(token, "quote_type") ? "type"
                                                  : "pattern",
                    token->span);
            }
            i = j + 1;
            continue;
        }
        if ((ident_is(token, "quote_block") ||
             ident_is(token, "quote_item")) &&
            i + 1 < body_count &&
            body[i + 1].kind == FREYA_TOK_COLON &&
            !(i > 0 && body[i - 1].kind == FREYA_TOK_DOT)) {
            int depth = 1;
            size_t j = i + 2;
            size_t inner_start = i + 2;
            if (j < body_count &&
                body[j].kind == FREYA_TOK_NEWLINE) {
                j++;
                inner_start = j;
            }
            for (; j < body_count; j++) {
                if (token_opens_block(body, body_count, j)) {
                    depth++;
                } else if (body[j].kind == FREYA_TOK_END) {
                    depth--;
                    if (depth == 0) {
                        break;
                    }
                }
            }
            if (j >= body_count) {
                snprintf(message, message_capacity,
                         "unterminated quote form");
                *error_span = token->span;
                return 0;
            }
            freya_macro_emit_tokens_ast(arena, out, &body[inner_start],
                            j - inner_start,
                            ident_is(token, "quote_block") ? "block"
                                                           : "items",
                            token->span);
            i = j + 1;
            continue;
        }
        freya_macro_tv_push(out, *token);
        i++;
    }
    return 1;
}

