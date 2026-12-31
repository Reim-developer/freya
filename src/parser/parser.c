#include "parser/internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Syntax diagnostics per parse run are capped at
   FREYA_PARSER_MAX_ERRORS (parser/internal.h), the same
   bound the shared diagnostic budget enforces for every
   stage. Past the cap the parser keeps recovering so it
   always terminates, and each independent error it would
   have reported is counted into the shared budget's
   summary instead of being added. An error suppressed
   only because its construct already reported one is a
   cascade, not a cap suppression, and is not counted. */

int freya_parser_report_error(Parser *parser) {
    parser->failed = 1;
    if (parser->error_count >= FREYA_PARSER_MAX_ERRORS &&
        !parser->suppress) {
        freya_diag_note_suppressed(parser->arena, parser->diags,
                                   0);
    }
    if (parser->suppress ||
        parser->error_count >= FREYA_PARSER_MAX_ERRORS) {
        parser->suppress = 1;
        return 0;
    }
    parser->suppress = 1;
    parser->error_count++;
    return 1;
}

void freya_parser_error_at(Parser *parser, FreyaSpan span,
                           FreyaDiagCode code, const char *message) {
    if (freya_parser_report_error(parser)) {
        /* An expected-token diagnostic labels its caret with
           the expectation itself; every other code takes the
           code table's label and help. */
        const char *label =
            code == FREYA_DIAG_PARSE_EXPECTED ? message : NULL;
        freya_diag_add_ex(parser->arena, parser->diags, span, code,
                          label, NULL, "%s", message);
    }
}

void freya_parser_error_ex(Parser *parser, FreyaSpan span,
                           FreyaDiagCode code, const char *label,
                           const char *help, const char *message) {
    if (freya_parser_report_error(parser)) {
        freya_diag_add_ex(parser->arena, parser->diags, span, code,
                          label, help, "%s", message);
    }
}

/* A diagnostic for a declaration that still parses exactly
   as written (a removed spelling, a missing or misplaced
   visibility): report it without suppressing the rest of the
   declaration, so every such site is named and no recovery
   synchronization skips the following member. */
void freya_parser_error_ex_recoverable(Parser *parser,
                                       FreyaSpan span,
                                       FreyaDiagCode code,
                                       const char *label,
                                       const char *help,
                                       const char *message) {
    parser->failed = 1;
    if (parser->error_count >= FREYA_PARSER_MAX_ERRORS &&
        !parser->suppress) {
        freya_diag_note_suppressed(parser->arena, parser->diags,
                                   0);
    }
    if (parser->suppress ||
        parser->error_count >= FREYA_PARSER_MAX_ERRORS) {
        return;
    }
    parser->error_count++;
    freya_diag_add_ex(parser->arena, parser->diags, span, code,
                      label, help, "%s", message);
}

/* Visibility is one tier per declaration, stored in is_pub:
   0 PRIVATE (module), 1 PUBLIC (project), 2 EXPORT (outside
   the package, the stable API). EXPORT includes PUBLIC
   includes PRIVATE for access; stacked tiers are an error. */
int freya_parser_parse_visibility(Parser *parser, int *is_pub) {
    int written = 0;
    *is_pub = 0;
    while (check(parser, FREYA_TOK_PUBLIC) ||
           check(parser, FREYA_TOK_PRIVATE) ||
           check(parser, FREYA_TOK_EXPORT)) {
        const FreyaToken *token = advance(parser);
        if (written) {
            freya_parser_error_ex_recoverable(
                parser, token->span, FREYA_DIAG_PARSE_VISIBILITY,
                "visibility is declared once",
                "write exactly one of 'PRIVATE', 'PUBLIC', or "
                "'EXPORT'",
                "visibility is declared more than once; write "
                "exactly one of 'PRIVATE', 'PUBLIC', or "
                "'EXPORT'");
        } else {
            *is_pub = token->kind == FREYA_TOK_EXPORT
                          ? 2
                          : token->kind != FREYA_TOK_PRIVATE;
        }
        written = 1;
    }
    return written;
}

void freya_parser_require_visibility(Parser *parser, int written,
                                     FreyaSpan span,
                                     const char *what,
                                     const char *help) {
    char message[192];
    if (written) {
        return;
    }
    snprintf(message, sizeof message,
             "%s %s must declare 'PRIVATE', 'PUBLIC', or "
             "'EXPORT'; "
             "visibility has no default",
             strchr("aeio", what[0]) != NULL ? "an" : "a", what);
    freya_parser_error_ex_recoverable(
        parser, span, FREYA_DIAG_PARSE_VISIBILITY,
        "explicit visibility required", help, message);
}

int freya_parser_at_reference(const Parser *parser, size_t ahead) {
    const FreyaToken *token = peek_at(parser, ahead);
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, "REFERENCE") == 0;
}

int freya_parser_reference_prefix_ahead(const Parser *parser) {
    return freya_parser_at_reference(parser, 0) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT;
}

static int at_binding_mode_word(const Parser *parser, size_t ahead) {
    const FreyaToken *next;
    if (peek_at(parser, ahead)->kind == FREYA_TOK_MUTABLE) {
        return 1;
    }
    if (!at_word(parser, ahead, "IMMUTABLE") &&
        !at_word(parser, ahead, "VALUE") &&
        !at_word(parser, ahead, "REFERENCE")) {
        return 0;
    }
    next = peek_at(parser, ahead + 1);
    return next->kind == FREYA_TOK_IDENT ||
           next->kind == FREYA_TOK_MUTABLE ||
           next->kind == FREYA_TOK_VARIABLE ||
           next->kind == FREYA_TOK_ARRAY ||
           next->kind == FREYA_TOK_SHARED ||
           next->kind == FREYA_TOK_LPAREN;
}

static void binding_mode_error(Parser *parser, FreyaSpan span,
                               const char *message) {
    freya_parser_error_ex_recoverable(
        parser, span, FREYA_DIAG_PARSE_UNEXPECTED,
        "invalid binding mode", NULL, message);
}

/* Every binding writes mutability first and value/reference
   second: MUTABLE VALUE, IMMUTABLE VALUE, MUTABLE REFERENCE,
   or IMMUTABLE REFERENCE. SHADOW, when the surface allows it,
   follows the complete mode. Missing, repeated, conflicting,
   and reversed mode words are plain errors. */
void freya_parser_parse_binding_mode(Parser *parser, int *is_mutable,
                                     int *is_reference,
                                     int *is_shadow) {
    int mutability_seen = 0;
    int kind_seen = 0;
    FreyaSpan span = peek(parser)->span;
    *is_mutable = 0;
    *is_reference = 0;
    if (is_shadow != NULL) {
        *is_shadow = 0;
        if (at_word(parser, 0, "SHADOW") &&
            at_binding_mode_word(parser, 1)) {
            binding_mode_error(parser, peek(parser)->span,
                               "SHADOW follows the binding mode");
            advance(parser);
            *is_shadow = 1;
        }
    }
    while (at_binding_mode_word(parser, 0)) {
        const FreyaToken *token = peek(parser);
        if (token->kind == FREYA_TOK_MUTABLE ||
            at_word(parser, 0, "IMMUTABLE")) {
            if (mutability_seen || kind_seen) {
                binding_mode_error(
                    parser, token->span,
                    "binding mutability is declared once, before "
                    "VALUE or REFERENCE");
            } else {
                *is_mutable = token->kind == FREYA_TOK_MUTABLE;
            }
            mutability_seen = 1;
        } else {
            if (!mutability_seen) {
                binding_mode_error(
                    parser, token->span,
                    "binding mutability precedes VALUE or REFERENCE");
            }
            if (kind_seen) {
                binding_mode_error(
                    parser, token->span,
                    "binding VALUE or REFERENCE is declared once");
            } else {
                *is_reference = at_word(parser, 0, "REFERENCE");
            }
            kind_seen = 1;
        }
        advance(parser);
    }
    if (!mutability_seen || !kind_seen) {
        binding_mode_error(
            parser, span,
            "every binding declares MUTABLE or IMMUTABLE, then "
            "VALUE or REFERENCE");
    }
    if (is_shadow != NULL) {
        if (match_word(parser, "SHADOW")) {
            *is_shadow = 1;
        }
        while (at_word(parser, 0, "SHADOW") &&
               peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            binding_mode_error(parser, peek(parser)->span,
                               "SHADOW is declared once");
            advance(parser);
            *is_shadow = 1;
        }
    }
}

void freya_parser_parse_binding_mode_restricted(
    Parser *parser, int *is_mutable, int *is_reference,
    int *is_shadow, int allow_mutable, int allow_reference,
    const char *what) {
    FreyaSpan span = peek(parser)->span;
    char message[160];
    freya_parser_parse_binding_mode(parser, is_mutable, is_reference,
                                    is_shadow);
    if (!allow_mutable && *is_mutable) {
        snprintf(message, sizeof message,
                 "%s cannot declare MUTABLE", what);
        binding_mode_error(parser, span, message);
    }
    if (!allow_reference && *is_reference) {
        snprintf(message, sizeof message,
                 "%s cannot declare REFERENCE", what);
        binding_mode_error(parser, span, message);
    }
}

void freya_parser_parse_param_prefix(Parser *parser, int *is_mutable,
                                    int *is_shadow,
                                    int *is_reference) {
    freya_parser_parse_binding_mode(parser, is_mutable, is_reference,
                                    is_shadow);
    if (check(parser, FREYA_TOK_VARIABLE)) {
        binding_mode_error(parser, peek(parser)->span,
                           "a parameter binding has no VARIABLE");
        advance(parser);
    }
}

void freya_parser_parse_field_prefix(Parser *parser, int *is_mutable,
                                    int *is_reference) {
    freya_parser_parse_binding_mode(parser, is_mutable, is_reference,
                                    NULL);
    if (!match_word(parser, "FIELD")) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_EXPECTED,
                              "expected 'FIELD' before the field name");
    }
}

FreyaType *freya_parser_parse_return_type(Parser *parser,
                                         int *return_is_reference) {
    int is_mutable = 0;
    FreyaType *type;
    freya_parser_parse_binding_mode_restricted(
        parser, &is_mutable, return_is_reference, NULL, 0, 1,
        "a return binding");
    type = freya_parser_parse_type(parser);
    if (type != NULL) {
        type->binding_is_mutable = is_mutable;
        type->binding_is_reference = *return_is_reference;
    }
    return type;
}

void freya_parser_error_module_dot(Parser *parser, FreyaSpan span,
                                   const char *alias,
                                   const char *name) {
    char help[256];
    if (parser->error_count >= FREYA_PARSER_MAX_ERRORS) {
        freya_diag_note_suppressed(parser->arena, parser->diags,
                                   0);
        parser->failed = 1;
        return;
    }
    parser->failed = 1;
    parser->error_count++;
    snprintf(help, sizeof help, "write '%s::%s'", alias, name);
    freya_diag_add_ex(parser->arena, parser->diags, span,
                      FREYA_DIAG_PARSE_MODULE_ACCESS,
                      "module access uses '::'", help,
                      "module access uses '::', not '.': "
                      "'%s.%s' is not valid",
                      alias, name);
}

void freya_parser_expect_word(Parser *parser, const char *word,
                              const char *what) {
    if (match_word(parser, word)) {
        return;
    }
    if (freya_parser_report_error(parser)) {
        char label[160];
        snprintf(label, sizeof label, "expected %s", what);
        freya_diag_add_expected(
            parser->arena, parser->diags, peek(parser)->span,
            FREYA_DIAG_PARSE_EXPECTED, what,
            freya_token_kind_name(peek(parser)->kind), label, NULL,
            "expected %s, found %s", what,
            freya_token_kind_name(peek(parser)->kind));
    }
}

const FreyaToken *freya_parser_expect(Parser *parser, FreyaTokenKind kind,
                                const char *what) {
    if (check(parser, kind)) {
        return advance(parser);
    }
    if (freya_parser_report_error(parser)) {
        char label[160];
        snprintf(label, sizeof label, "expected %s", what);
        freya_diag_add_expected(
            parser->arena, parser->diags, peek(parser)->span,
            FREYA_DIAG_PARSE_EXPECTED, what,
            freya_token_kind_name(peek(parser)->kind), label, NULL,
            "expected %s, found %s", what,
            freya_token_kind_name(peek(parser)->kind));
    }
    return peek(parser);
}


static int at_kind_word(const Parser *parser, const char *word) {
    const FreyaToken *token = peek(parser);
    /* Synthesized tokens may carry no text; the reserved kind
       words match by token kind as well as by spelling. */
    if (strcmp(word, "FUNCTION") == 0 &&
        token->kind == FREYA_TOK_FUNCTION) {
        return 1;
    }
    if (strcmp(word, "STRUCTURE") == 0 &&
        token->kind == FREYA_TOK_STRUCT) {
        return 1;
    }
    if (strcmp(word, "ENUMERATION") == 0 &&
        token->kind == FREYA_TOK_ENUM) {
        return 1;
    }
    if (strcmp(word, "TRAIT") == 0 &&
        token->kind == FREYA_TOK_TRAIT) {
        return 1;
    }
    if (strcmp(word, "IMPLEMENT") == 0 &&
        token->kind == FREYA_TOK_IMPLEMENT) {
        return 1;
    }
    if (token->text != NULL && strcmp(token->text, word) == 0) {
        return 1;
    }
    return 0;
}

void freya_parser_expect_named_end(Parser *parser,
                                   const char *kind,
                                   const char *name,
                                   FreyaSpan opening) {
    char expected[192];
    char message[512];
    char help[256];
    FreyaSpan end_span;
    if (name != NULL) {
        snprintf(expected, sizeof expected, "'END %s %s'", kind,
                 name);
    } else {
        snprintf(expected, sizeof expected, "'END %s'", kind);
    }
    if (!check(parser, FREYA_TOK_END)) {
        freya_parser_expect(parser, FREYA_TOK_END, expected);
        return;
    }
    end_span = advance(parser)->span; /* END */
    if (!at_kind_word(parser, kind)) {
        /* A different kind word followed by a name is consumed
           so recovery stays on the closing line; anything else
           (a bare END) is left for the caller. */
        static const char *const kinds[] = {
            "FUNCTION", "CLASS",      "STRUCTURE", "ENUMERATION",
            "TRAIT",    "IMPLEMENT",  "CONSTRUCTOR", "PROPERTY",
            "ANNOTATION", NULL};
        size_t i;
        const char *found = NULL;
        for (i = 0; kinds[i] != NULL; i++) {
            if (at_kind_word(parser, kinds[i])) {
                found = kinds[i];
                break;
            }
        }
        if (found != NULL) {
            FreyaSpan found_span = advance(parser)->span;
            const char *found_name = NULL;
            if (check(parser, FREYA_TOK_IDENT)) {
                found_name = advance(parser)->text;
            }
            snprintf(message, sizeof message,
                     "'END %s%s%s' does not close the %s%s%s "
                     "opened at line %zu column %zu",
                     found, found_name != NULL ? " " : "",
                     found_name != NULL ? found_name : "", kind,
                     name != NULL ? " " : "",
                     name != NULL ? name : "", opening.line,
                     opening.column);
            snprintf(help, sizeof help, "close it with %s",
                     expected);
            freya_parser_error_ex_recoverable(
                parser, found_span, FREYA_DIAG_PARSE_EXPECTED,
                "closing kind does not match", help, message);
        } else {
            snprintf(message, sizeof message,
                     "a bare 'END' does not close the %s%s%s "
                     "opened at line %zu column %zu; write %s",
                     kind, name != NULL ? " " : "",
                     name != NULL ? name : "", opening.line,
                     opening.column, expected);
            snprintf(help, sizeof help, "write %s", expected);
            freya_parser_error_ex_recoverable(
                parser, end_span, FREYA_DIAG_PARSE_EXPECTED,
                "named block closes with its kind and name", help,
                message);
        }
        return;
    }
    advance(parser); /* kind word */
    if (name == NULL) {
        if (check(parser, FREYA_TOK_IDENT)) {
            const FreyaToken *extra = advance(parser);
            snprintf(message, sizeof message,
                     "'END %s' takes no name; '%s' does not "
                     "belong to the %s opened at line %zu "
                     "column %zu",
                     kind, extra->text, kind, opening.line,
                     opening.column);
            snprintf(help, sizeof help, "write %s", expected);
            freya_parser_error_ex_recoverable(
                parser, extra->span, FREYA_DIAG_PARSE_EXPECTED,
                "this closing form takes no name", help, message);
        }
        return;
    }
    if (peek(parser)->text == NULL ||
        peek(parser)->kind == FREYA_TOK_NEWLINE ||
        peek(parser)->kind == FREYA_TOK_EOF ||
        peek(parser)->kind == FREYA_TOK_END) {
        snprintf(message, sizeof message,
                 "expected %s to close the %s %s opened at "
                 "line %zu column %zu",
                 expected, kind, name, opening.line,
                 opening.column);
        snprintf(help, sizeof help, "write %s", expected);
        freya_parser_error_ex_recoverable(
            parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
            "closing name is required", help, message);
        return;
    }
    {
        const FreyaToken *closing = advance(parser);
        if (strcmp(closing->text, name) != 0) {
            snprintf(message, sizeof message,
                     "'END %s %s' does not close %s %s opened "
                     "at line %zu column %zu",
                     kind, closing->text, kind, name, opening.line,
                     opening.column);
            snprintf(help, sizeof help, "close it with %s",
                     expected);
            freya_parser_error_ex_recoverable(
                parser, closing->span, FREYA_DIAG_PARSE_EXPECTED,
                "closing name does not match", help, message);
        }
    }
}

/* Member loops (structure, enumeration, trait, implement,
   class) have no else of their own: synchronize_line stopping at one
   would loop forever on the same token, so member recovery
   consumes it and resynchronizes at the next line. */
void freya_parser_synchronize_member(Parser *parser) {
    freya_parser_synchronize_line(parser);
    if (check(parser, FREYA_TOK_ELSE)) {
        advance(parser);
        parser->suppress = 1;
        freya_parser_synchronize_line(parser);
    }
}

void freya_parser_synchronize_line(Parser *parser) {
    while (!check(parser, FREYA_TOK_NEWLINE) &&
           !check(parser, FREYA_TOK_END) &&
           !check(parser, FREYA_TOK_ELSE) &&
           !check(parser, FREYA_TOK_EOF)) {
        advance(parser);
    }
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
    }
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
    case FREYA_TOK_PUBLIC:
    case FREYA_TOK_PRIVATE:
    case FREYA_TOK_EXPORT:
    case FREYA_TOK_FUNCTION:
    case FREYA_TOK_STRUCT:
    case FREYA_TOK_ENUM:
    case FREYA_TOK_IMPLEMENT:
    case FREYA_TOK_TRAIT:
    case FREYA_TOK_TYPE:
    case FREYA_TOK_GENERATOR:
    case FREYA_TOK_ASYNC:
    case FREYA_TOK_UNSAFE:
    case FREYA_TOK_EOF:
        return 1;
    case FREYA_TOK_IDENT: {
        static const char *const DECLARATION_WORDS[] = {
            "CLASS", "TEST", "SETUP", "TEARDOWN", "FROM",
        };
        if (FREYA_PARSER_TEXT_IN(peek(parser)->text,
                                 DECLARATION_WORDS)) {
            return 1;
        }
        return 0;
    }
    default:
        return 0;
    }
}

void freya_parser_synchronize_item(Parser *parser) {
    while (!at_item_starter(parser)) {
        advance(parser);
    }
    if (!check(parser, FREYA_TOK_EOF)) {
        parser->suppress = 0;
    }
}

void freya_parser_expect_statement_end(Parser *parser) {
    if (check(parser, FREYA_TOK_NEWLINE)) {
        skip_newlines(parser);
        return;
    }
    if (check(parser, FREYA_TOK_END) ||
        check(parser, FREYA_TOK_ELSE) || check(parser, FREYA_TOK_EOF)) {
        return;
    }
    if (freya_parser_report_error(parser)) {
        freya_diag_add_ex(parser->arena, parser->diags,
                          peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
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
        branch.condition = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the condition");
        freya_parser_parse_block(parser, &branch.body);
        FREYA_VEC_PUSH(parser->arena, &stmt->branches, FreyaBranch, branch);
        if (check(parser, FREYA_TOK_ELSE) &&
            peek_at(parser, 1)->kind == FREYA_TOK_IF) {
            advance(parser); /* else */
            advance(parser); /* if */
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
    freya_parser_expect(parser, FREYA_TOK_END, "'END' to close the if statement");
    freya_parser_expect_statement_end(parser);
    return stmt;
}

/* Wraps a cleanup expression in a synthesized void lambda so
   defer and using capture locals exactly like a written
   lambda, and the checker and compiler need no second
   capture mechanism. The expression result is discarded. */
static FreyaExpr *make_cleanup_lambda(Parser *parser,
                                      FreyaExpr *cleanup,
                                      FreyaSpan span) {
    FreyaFunction *function =
        freya_parser_new_function(parser, "<defer>", span);
    FreyaStmt *body =
        freya_parser_new_stmt(parser, FREYA_STMT_EXPR, span);
    function->is_lambda = 1;
    function->return_type =
        freya_parser_new_type(parser, FREYA_TYPE_VOID, span);
    body->expr = cleanup;
    FREYA_VEC_PUSH(parser->arena, &function->body, FreyaStmt *, body);
    return freya_parser_make_lambda_expr(parser, function, span);
}


/* Select statement. The keywords are contextual: 'select'
   followed by ':' opens the statement, and 'case', 'default',
   and 'after' are recognized only inside it, so existing
   identifiers keep their meaning everywhere else. Each arm
   closes with 'end', like a match arm:

       select:
           case value = jobs.recv():
               ...
           end
           case ok = results.send(item):
               ...
           end
           case after(50):
               ...
           end
           default:
               ...
           end
       end
*/
static int at_contextual(const Parser *parser, const char *word) {
    const FreyaToken *token = peek(parser);
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, word) == 0;
}

static FreyaStmt *parse_select(Parser *parser) {
    FreyaSpan span = advance(parser)->span; /* select */
    FreyaStmt *stmt =
        freya_parser_new_stmt(parser, FREYA_STMT_SELECT, span);
    freya_parser_expect(parser, FREYA_TOK_COLON, "':' after 'SELECT'");
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) &&
           !check(parser, FREYA_TOK_EOF)) {
        FreyaSelectArm arm;
        memset(&arm, 0, sizeof arm);
        freya_vec_init(&arm.body, sizeof(FreyaStmt *));
        arm.span = peek(parser)->span;
        if (at_contextual(parser, "DEFAULT") &&
            peek_at(parser, 1)->kind == FREYA_TOK_COLON) {
            advance(parser);
            advance(parser);
            arm.kind = FREYA_SELECT_DEFAULT;
        } else {
            FreyaExpr *head;
            if (!at_contextual(parser, "CASE")) {
                freya_parser_error_ex(
                    parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_EXPECTED,
                    "expected a select case",
                    "write 'CASE IMMUTABLE VALUE value = "
                    "channel.recv():', "
                    "'CASE IMMUTABLE VALUE ok = "
                    "channel.send(value):', "
                    "'CASE AFTER(milliseconds):', or 'DEFAULT:'",
                    "a select arm starts with 'CASE' or 'DEFAULT'");
                freya_parser_synchronize_line(parser);
                skip_newlines(parser);
                continue;
            }
            advance(parser); /* case */
            if (!(at_contextual(parser, "AFTER") &&
                  peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) &&
                !(check(parser, FREYA_TOK_IDENT) &&
                  peek(parser)->text != NULL &&
                  strcmp(peek(parser)->text, "_") == 0 &&
                  peek_at(parser, 1)->kind == FREYA_TOK_ASSIGN)) {
                /* A named select result is a binding. AFTER and
                   a discard bind nothing and take no mode. If no
                   binding follows, the mode parser reports the
                   missing mode and recovery continues at the
                   channel expression. */
                size_t ahead = 0;
                int has_binding = 0;
                while (peek_at(parser, ahead)->kind ==
                           FREYA_TOK_MUTABLE ||
                       at_word(parser, ahead, "IMMUTABLE") ||
                       at_word(parser, ahead, "VALUE") ||
                       at_word(parser, ahead, "REFERENCE") ||
                       at_word(parser, ahead, "SHADOW")) {
                    ahead++;
                }
                has_binding =
                    peek_at(parser, ahead)->kind == FREYA_TOK_IDENT &&
                    peek_at(parser, ahead + 1)->kind ==
                        FREYA_TOK_ASSIGN;
                if (has_binding || ahead > 0) {
                    freya_parser_parse_binding_mode(
                        parser, &arm.binding_is_mutable,
                        &arm.binding_is_reference,
                        &arm.binding_is_shadow);
                }
            }
            if (check(parser, FREYA_TOK_IDENT) &&
                peek_at(parser, 1)->kind == FREYA_TOK_ASSIGN) {
                const FreyaToken *binding = advance(parser);
                advance(parser); /* = */
                arm.binding_span = binding->span;
                if (binding->text != NULL &&
                    strcmp(binding->text, "_") != 0) {
                    arm.binding = binding->text;
                }
            }
            if (at_contextual(parser, "AFTER") &&
                peek_at(parser, 1)->kind == FREYA_TOK_LPAREN) {
                advance(parser);
                advance(parser);
                arm.kind = FREYA_SELECT_AFTER;
                skip_newlines(parser);
                arm.value = freya_parser_parse_expr(parser);
                skip_newlines(parser);
                freya_parser_expect(parser, FREYA_TOK_RPAREN,
                                    "')' after the after duration");
                if (arm.binding != NULL) {
                    freya_parser_error_ex(
                        parser, arm.binding_span,
                        FREYA_DIAG_PARSE_UNEXPECTED,
                        "after binds no value",
                        "write 'CASE AFTER(milliseconds):' with "
                        "no binding",
                        "an after case has no result to bind");
                    arm.binding = NULL;
                }
            } else {
                head = freya_parser_parse_expr(parser);
                if (head->kind != FREYA_EXPR_METHOD_CALL ||
                    head->text == NULL ||
                    (strcmp(head->text, "recv") != 0 &&
                     strcmp(head->text, "send") != 0)) {
                    freya_parser_error_ex(
                        parser, head->span,
                        FREYA_DIAG_PARSE_UNEXPECTED,
                        "not a channel operation",
                        "write 'CASE IMMUTABLE VALUE value = "
                        "channel.recv():' or "
                        "'CASE IMMUTABLE VALUE ok = "
                        "channel.send(value):'",
                        "a select case waits on channel.recv(), "
                        "channel.send(value), or after(milliseconds)");
                    arm.kind = FREYA_SELECT_RECV;
                    arm.channel = head;
                } else if (strcmp(head->text, "recv") == 0) {
                    arm.kind = FREYA_SELECT_RECV;
                    arm.channel = head->left;
                    if (head->args.count != 0) {
                        freya_parser_error_at(
                            parser, head->span,
                            FREYA_DIAG_ARG_COUNT,
                            "channel.recv() in a select case "
                            "takes no arguments");
                    }
                } else {
                    arm.kind = FREYA_SELECT_SEND;
                    arm.channel = head->left;
                    if (head->args.count != 1) {
                        freya_parser_error_at(
                            parser, head->span,
                            FREYA_DIAG_ARG_COUNT,
                            "channel.send(value) in a select case "
                            "takes exactly one value");
                    } else {
                        arm.value = *(FreyaExpr **)freya_vec_get(
                            &head->args, 0);
                        if (head->arg_names.count > 0 &&
                            *(const char *const *)freya_vec_get(
                                &head->arg_names, 0) != NULL) {
                            freya_parser_error_at(
                                parser, head->span,
                                FREYA_DIAG_ARG_NAMED,
                                "channel.send(value) in a select "
                                "case takes no named argument");
                        }
                    }
                }
            }
            freya_parser_expect(parser, FREYA_TOK_COLON,
                                "':' after the select case");
        }
        freya_parser_parse_block(parser, &arm.body);
        freya_parser_expect(parser, FREYA_TOK_END,
                            "'END' to close the select arm");
        FREYA_VEC_PUSH(parser->arena, &stmt->select_arms,
                       FreyaSelectArm, arm);
        if (parser->suppress) {
            freya_parser_synchronize_line(parser);
        }
        skip_newlines(parser);
    }
    freya_parser_expect(parser, FREYA_TOK_END,
                        "'END' to close the select");
    freya_parser_expect_statement_end(parser);
    return stmt;
}

static int at_local_binding(const Parser *parser) {
    size_t ahead = 0;
    if (peek_at(parser, 0)->kind == FREYA_TOK_VARIABLE ||
        peek_at(parser, 0)->kind == FREYA_TOK_MUTABLE) {
        return 1;
    }
    if (!at_word(parser, 0, "IMMUTABLE") &&
        !at_word(parser, 0, "VALUE") &&
        !at_word(parser, 0, "REFERENCE") &&
        !at_word(parser, 0, "SHADOW")) {
        return 0;
    }
    while (peek_at(parser, ahead)->kind == FREYA_TOK_MUTABLE ||
           at_word(parser, ahead, "IMMUTABLE") ||
           at_word(parser, ahead, "VALUE") ||
           at_word(parser, ahead, "REFERENCE") ||
           at_word(parser, ahead, "SHADOW")) {
        ahead++;
    }
    if (peek_at(parser, ahead)->kind == FREYA_TOK_VARIABLE) {
        return 1;
    }
    return peek_at(parser, ahead)->kind == FREYA_TOK_IDENT &&
           (peek_at(parser, ahead + 1)->kind == FREYA_TOK_COLON ||
            peek_at(parser, ahead + 1)->kind == FREYA_TOK_ASSIGN);
}

FreyaStmt *freya_parser_parse_stmt(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaStmt *stmt;
    if (token->kind == FREYA_TOK_IDENT && token->text != NULL &&
        strcmp(token->text, "SELECT") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_COLON) {
        return parse_select(parser);
    }
    if (at_local_binding(parser)) {
        const FreyaToken *name;
        int destructuring =
            check(parser, FREYA_TOK_VARIABLE) &&
            peek_at(parser, 1)->kind == FREYA_TOK_LPAREN;
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_VARIABLE,
                                     token->span);
        if (destructuring) {
            advance(parser); /* VARIABLE */
        } else {
            freya_parser_parse_binding_mode(
                parser, &stmt->is_mutable, &stmt->is_reference,
                &stmt->is_shadow);
            if (!match(parser, FREYA_TOK_VARIABLE)) {
                freya_parser_error_at(
                    parser, peek(parser)->span,
                    FREYA_DIAG_PARSE_EXPECTED,
                    "expected 'VARIABLE' after the binding mode");
            }
            if (check(parser, FREYA_TOK_LPAREN)) {
                freya_parser_error_ex_recoverable(
                    parser, token->span,
                    FREYA_DIAG_PARSE_UNEXPECTED,
                    "invalid destructuring mode", NULL,
                    "destructuring declares the binding mode on "
                    "each named binding");
                destructuring = 1;
            }
        }
        if (destructuring && match(parser, FREYA_TOK_LPAREN)) {
            skip_newlines(parser);
            for (;;) {
                const FreyaToken *binding_name;
                FreyaBinding binding;
                int binding_mutable = 0;
                int binding_shadow = 0;
                int binding_reference = 0;
                int discard =
                    check(parser, FREYA_TOK_IDENT) &&
                    peek(parser)->text != NULL &&
                    strcmp(peek(parser)->text, "_") == 0;
                if (!discard) {
                    freya_parser_parse_binding_mode(
                        parser, &binding_mutable,
                        &binding_reference, &binding_shadow);
                }
                binding_name =
                    freya_parser_expect(parser, FREYA_TOK_IDENT,
                           "a binding name or '_' in destructuring");
                memset(&binding, 0, sizeof binding);
                binding.span = binding_name->span;
                binding.is_mutable = binding_mutable;
                binding.is_shadow = binding_shadow;
                binding.is_reference = binding_reference;
                if (binding_name->text != NULL &&
                    strcmp(binding_name->text, "_") != 0) {
                    binding.name = binding_name->text;
                    if (check(parser, FREYA_TOK_COMMA) ||
                        check(parser, FREYA_TOK_RPAREN)) {
                        binding.type = NULL;
                        binding.annotation_missing = 1;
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
            freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                                "'=' before the initializer");
            skip_newlines(parser);
            stmt->expr = freya_parser_parse_expr_otherwise(parser);
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                                   "a variable name");
        stmt->name = name->text;
        stmt->name_span = name->span;
        if (check(parser, FREYA_TOK_ASSIGN)) {
            stmt->declared = NULL;
            stmt->annotation_missing = 1;
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON,
                                "':' after the variable name");
            stmt->declared = freya_parser_parse_type(parser);
        }
        freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                            "'=' before the initializer");
        skip_newlines(parser);
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    switch (token->kind) {
    case FREYA_TOK_IF:
        return parse_if(parser);
    case FREYA_TOK_WHILE:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_WHILE, token->span);
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the condition");
        freya_parser_parse_block(parser, &stmt->body);
        freya_parser_expect(parser, FREYA_TOK_END, "'END' to close the while loop");
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_FOR: {
        const FreyaToken *name;
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_FOR, token->span);
        freya_parser_parse_binding_mode(parser, &stmt->is_mutable,
                                        &stmt->is_reference,
                                        &stmt->is_shadow);
        if (check(parser, FREYA_TOK_VARIABLE)) {
            freya_parser_error_ex_recoverable(
                parser, peek(parser)->span,
                FREYA_DIAG_PARSE_UNEXPECTED, "invalid loop binding",
                NULL, "a loop binding has no VARIABLE");
            advance(parser);
        }
        name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a loop variable name");
        stmt->name = name->text;
        stmt->name_span = name->span;
        if (check(parser, FREYA_TOK_IN)) {
            advance(parser); /* in */
            stmt->declared = NULL; /* inferred from the iterable */
            stmt->annotation_missing = 1;
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the loop variable");
            stmt->declared = freya_parser_parse_type(parser);
            freya_parser_expect(parser, FREYA_TOK_IN, "'IN' after the loop variable type");
        }
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the iterable");
        freya_parser_parse_block(parser, &stmt->body);
        freya_parser_expect(parser, FREYA_TOK_END, "'END' to close the for loop");
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_DO:
        advance(parser); /* DO */
        freya_parser_expect(parser, FREYA_TOK_NOTHING,
                            "'NOTHING' after 'DO'");
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_DO_NOTHING,
                                     token->span);
        freya_parser_expect_statement_end(parser);
        return stmt;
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
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_DEFER:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_DEFER,
                                     token->span);
        stmt->expr = make_cleanup_lambda(
            parser, freya_parser_parse_expr_otherwise(parser), token->span);
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_USING: {
        const FreyaToken *name;
        FreyaExpr *receiver;
        FreyaExpr *close_call;
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_USING,
                                     token->span);
        freya_parser_parse_binding_mode(parser, &stmt->is_mutable,
                                        &stmt->is_reference,
                                        &stmt->is_shadow);
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                                   "a resource name after 'USING'");
        stmt->name = name->text;
        stmt->name_span = name->span;
        if (check(parser, FREYA_TOK_ASSIGN)) {
            stmt->declared = NULL;
            stmt->annotation_missing = 1;
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON,
                                "':' after the resource name");
            stmt->declared = freya_parser_parse_type(parser);
        }
        freya_parser_expect(parser, FREYA_TOK_ASSIGN,
                            "'=' before the resource initializer");
        skip_newlines(parser);
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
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
                            "'END' to close the using block");
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    case FREYA_TOK_RETURN:
        advance(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_RETURN, token->span);
        if (!check(parser, FREYA_TOK_NEWLINE) &&
            !check(parser, FREYA_TOK_END) && !check(parser, FREYA_TOK_EOF)) {
            stmt->expr = freya_parser_parse_expr_otherwise(parser);
        }
        freya_parser_expect_statement_end(parser);
        return stmt;
    case FREYA_TOK_MATCH: {
        FreyaSpan span = advance(parser)->span;
        FreyaExpr *scrutinee;
        scrutinee = freya_parser_parse_binary(parser, 1);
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
            freya_parser_expect(parser, FREYA_TOK_END, "'END' to close the match");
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
    case FREYA_TOK_BIND: {
        FreyaSpan span = advance(parser)->span; /* BIND */
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_ASSIGN, span);
        skip_newlines(parser);
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect(parser, FREYA_TOK_TO,
                            "'TO' and the target after the bound "
                            "value");
        skip_newlines(parser);
        stmt->target = freya_parser_parse_postfix(parser);
        if (stmt->target->kind != FREYA_EXPR_NAME &&
            stmt->target->kind != FREYA_EXPR_FIELD &&
            stmt->target->kind != FREYA_EXPR_INDEX &&
            !(stmt->target->kind == FREYA_EXPR_ENUM_VARIANT &&
              stmt->target->bare_builtin_variant &&
              !stmt->target->qualified_call &&
              stmt->target->args.count == 0 &&
              stmt->target->type_args.count == 0)) {
            freya_parser_error_at(parser, stmt->target->span,
                FREYA_DIAG_PARSE_UNEXPECTED,
                     "the target of bind must be a variable, "
                     "field, or element");
        }
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    default: {
        FreyaExpr *expr = freya_parser_parse_expr_otherwise(parser);
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_EXPR, expr->span);
        stmt->expr = expr;
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
    }
}

/* Skips tokens to the 'end' closing the block whose body was
   refused for depth, counting nested block openers so inner
   'end' tokens do not stop the skip early. The closing 'end'
   is left for the caller, exactly as a parsed block leaves
   it. Only runs after a depth diagnostic, so an approximate
   opener set is acceptable: worst case is extra recovery
   diagnostics on input that already failed. */
static void skip_block_body(Parser *parser) {
    int nested = 0;
    for (;;) {
        FreyaTokenKind kind = peek(parser)->kind;
        if (kind == FREYA_TOK_EOF) {
            return;
        }
        if (kind == FREYA_TOK_END) {
            if (nested == 0) {
                return;
            }
            nested--;
        } else if (kind == FREYA_TOK_IF || kind == FREYA_TOK_FOR ||
                   kind == FREYA_TOK_WHILE ||
                   kind == FREYA_TOK_MATCH ||
                   kind == FREYA_TOK_FUNCTION ||
                   kind == FREYA_TOK_STRUCT ||
                   kind == FREYA_TOK_ENUM ||
                   kind == FREYA_TOK_TRAIT ||
                   kind == FREYA_TOK_IMPLEMENT) {
            nested++;
        }
        advance(parser);
    }
}

void freya_parser_parse_block(Parser *parser, FreyaVec *body) {
    size_t errors_before = parser->error_count;
    if (++parser->block_depth > FREYA_MAX_BLOCK_DEPTH) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_TOO_DEEP,
                              "block is nested too deeply");
        skip_block_body(parser);
        parser->block_depth--;
        return;
    }
    skip_newlines(parser);
    while (!check(parser, FREYA_TOK_END) &&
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
    if (body->count == 0 &&
        parser->error_count == errors_before) {
        /* An intentionally empty body says so: DO NOTHING is
           the one statement of an empty function, method,
           constructor, branch, loop, case, or block body. */
        freya_parser_error_ex_recoverable(
            parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
            "empty body",
            "write 'DO NOTHING' as the body when doing "
            "nothing is intended",
            "an empty body is not a statement; write "
            "'DO NOTHING' when doing nothing is intended");
    }
    parser->block_depth--;
}

