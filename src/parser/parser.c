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

/* A parameter mutability prefix: 'mutable variable' is mutable, no
   prefix is immutable, and a bare 'variable' is not a valid prefix.
   Returns the mutability. */
int freya_parser_parse_mutable_param(Parser *parser) {
    if (check(parser, FREYA_TOK_MUTABLE)) {
        advance(parser);
        if (!match(parser, FREYA_TOK_VARIABLE)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                "expected 'VARIABLE' after 'MUTABLE'",
                "write 'MUTABLE VARIABLE name: TYPE'",
                "expected 'VARIABLE' after 'MUTABLE', found a parameter "
                "name");
        }
        return 1;
    }
    if (check(parser, FREYA_TOK_VARIABLE)) {
        FreyaSpan span = advance(parser)->span;
        freya_parser_error_ex(
            parser, span, FREYA_DIAG_PARSE_UNEXPECTED,
            "'VARIABLE' alone does not make a parameter mutable",
            "write 'MUTABLE VARIABLE name: TYPE' for a mutable parameter, "
            "or 'name: TYPE' for an immutable one",
            "a bare 'VARIABLE' parameter is not valid; parameters are "
            "immutable unless declared 'MUTABLE VARIABLE'");
        return 1;
    }
    return 0;
}


int freya_parser_at_reference(const Parser *parser, size_t ahead) {
    const FreyaToken *token = peek_at(parser, ahead);
    return token->kind == FREYA_TOK_IDENT && token->text != NULL &&
           strcmp(token->text, "REFERENCE") == 0;
}

/* reference followed by a binding name: the prefix form. A
   following colon, comma, closing delimiter, '@', '::', '{', or
   '(' means reference is the name itself. */
int freya_parser_reference_prefix_ahead(const Parser *parser) {
    return freya_parser_at_reference(parser, 0) &&
           peek_at(parser, 1)->kind == FREYA_TOK_IDENT;
}

/* Parameter prefix in modifier order: mutable, shadow,
   reference, variable. Forms: 'mutable shadow reference
   name', 'mutable shadow variable name', 'shadow reference
   name', 'shadow variable name' is not a form (a plain
   parameter drops 'variable'), 'shadow name', and the same
   forms without 'shadow'. A parameter named shadow or
   reference (a colon follows) is not a prefix. */
void freya_parser_parse_param_prefix(Parser *parser, int *is_mutable,
                                    int *is_shadow,
                                    int *is_reference) {
    size_t ahead = 0;
    *is_mutable = 0;
    *is_shadow = 0;
    *is_reference = 0;
    if (peek_at(parser, ahead)->kind == FREYA_TOK_MUTABLE) {
        ahead++;
    }
    if (at_word(parser, ahead, "SHADOW") &&
        peek_at(parser, ahead + 1)->kind == FREYA_TOK_IDENT) {
        ahead++;
    }
    if (freya_parser_at_reference(parser, ahead) &&
        peek_at(parser, ahead + 1)->kind == FREYA_TOK_IDENT) {
        if (check(parser, FREYA_TOK_MUTABLE)) {
            advance(parser); /* mutable */
            *is_mutable = 1;
        }
        *is_shadow = match_word(parser, "SHADOW");
        advance(parser); /* reference */
        *is_reference = 1;
        return;
    }
    if (check(parser, FREYA_TOK_MUTABLE)) {
        advance(parser); /* mutable */
        *is_mutable = 1;
        *is_shadow = match_word(parser, "SHADOW");
        if (!match(parser, FREYA_TOK_VARIABLE)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                "expected 'VARIABLE' after 'MUTABLE'",
                "write 'MUTABLE VARIABLE name: TYPE'",
                "expected 'VARIABLE' after 'MUTABLE', found a "
                "parameter name");
        }
        if (freya_parser_reference_prefix_ahead(parser)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_UNEXPECTED,
                "'MUTABLE VARIABLE REFERENCE' is not a parameter form",
                "write 'MUTABLE REFERENCE name: type' for a "
                "rebindable alias, or 'REFERENCE name: type' for a "
                "fixed alias",
                "a reference parameter is written 'reference name: "
                "type' or 'mutable reference name: type', without "
                "'VARIABLE'");
            advance(parser); /* reference */
            *is_reference = 1;
        }
        return;
    }
    if (at_word(parser, 0, "SHADOW") &&
        peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
        !at_word(parser, 1, "VARIABLE")) {
        advance(parser); /* shadow */
        *is_shadow = 1;
        return;
    }
    *is_mutable = freya_parser_parse_mutable_param(parser);
}

void freya_parser_parse_field_prefix(Parser *parser, int *is_mutable,
                                    int *is_reference) {
    *is_mutable = 0;
    *is_reference = 0;
    if (check(parser, FREYA_TOK_MUTABLE)) {
        advance(parser); /* mutable */
        *is_mutable = 1;
    }
    if (at_word(parser, 0, "REFERENCE") &&
        at_word(parser, 1, "FIELD")) {
        advance(parser); /* reference */
        *is_reference = 1;
    }
    if (!match_word(parser, "FIELD")) {
        freya_parser_error_at(parser, peek(parser)->span,
                              FREYA_DIAG_PARSE_EXPECTED,
                              "expected 'FIELD' before the field name");
    }
}

FreyaType *freya_parser_parse_return_type(Parser *parser,
                                         int *return_is_reference) {
    *return_is_reference = 0;
    if (check(parser, FREYA_TOK_MUTABLE) &&
        freya_parser_at_reference(parser, 1)) {
        freya_parser_error_ex(
            parser, peek(parser)->span, FREYA_DIAG_PARSE_UNEXPECTED,
            "'MUTABLE REFERENCE' return is not a form",
            "write 'RETURNS REFERENCE TYPE'; the receiving binding "
            "decides whether the alias may rebind",
            "a reference return is written 'RETURNS REFERENCE TYPE'; "
            "'MUTABLE' belongs on the receiving binding");
        advance(parser); /* mutable */
        advance(parser); /* reference */
        *return_is_reference = 1;
        return freya_parser_parse_type(parser);
    }
    if (freya_parser_at_reference(parser, 0) &&
        (peek_at(parser, 1)->kind == FREYA_TOK_IDENT ||
         peek_at(parser, 1)->kind == FREYA_TOK_LPAREN)) {
        advance(parser); /* reference */
        *return_is_reference = 1;
        return freya_parser_parse_type(parser);
    }
    return freya_parser_parse_type(parser);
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
            "ANNOTATION", "MACRO_RULES", NULL};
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
    case FREYA_TOK_IMPORT:
    case FREYA_TOK_USE:
    case FREYA_TOK_GENERATOR:
    case FREYA_TOK_ASYNC:
    case FREYA_TOK_UNSAFE:
    case FREYA_TOK_EOF:
        return 1;
    case FREYA_TOK_IDENT: {
        static const char *const DECLARATION_WORDS[] = {
            "CLASS", "MACRO_RULES", "TEMPLATE", "MACRO",
            "COMPTIME", "TEST", "SETUP", "TEARDOWN",
        };
        if (FREYA_PARSER_TEXT_IN(peek(parser)->text,
                                 DECLARATION_WORDS)) {
            return 1;
        }
        return freya_parser_at_uses(parser) ||
               freya_parser_at_macro_invocation(parser);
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
                    "write 'CASE value = channel.recv():', "
                    "'CASE ok = channel.send(value):', "
                    "'CASE AFTER(milliseconds):', or 'DEFAULT:'",
                    "a select arm starts with 'CASE' or 'DEFAULT'");
                freya_parser_synchronize_line(parser);
                skip_newlines(parser);
                continue;
            }
            advance(parser); /* case */
            if (at_word(parser, 0, "SHADOW") &&
                peek_at(parser, 1)->kind == FREYA_TOK_IDENT &&
                peek_at(parser, 2)->kind == FREYA_TOK_ASSIGN) {
                advance(parser); /* shadow */
                arm.binding_is_shadow = 1;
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
                        "write 'CASE value = channel.recv():' or "
                        "'CASE ok = channel.send(value):'",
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

FreyaStmt *freya_parser_parse_stmt(Parser *parser) {
    const FreyaToken *token = peek(parser);
    FreyaStmt *stmt;
    if (freya_parser_at_macro_invocation(parser)) {
        return freya_parser_parse_macro_call_stmt(parser);
    }
    if (token->kind == FREYA_TOK_IDENT && token->text != NULL &&
        strcmp(token->text, "SELECT") == 0 &&
        peek_at(parser, 1)->kind == FREYA_TOK_COLON) {
        return parse_select(parser);
    }
    {
        /* Binding prefix in modifier order: mutable, shadow,
           reference, variable. The forms carrying shadow or
           reference parse here; plain and mutable variable
           parse in the switch below, which also handles
           destructuring. */
        size_t ahead = 0;
        int prefix_mutable = 0;
        int prefix_shadow = 0;
        int prefix_reference = 0;
        if (peek_at(parser, ahead)->kind == FREYA_TOK_MUTABLE) {
            prefix_mutable = 1;
            ahead++;
        }
        if (at_word(parser, ahead, "SHADOW")) {
            prefix_shadow = 1;
            ahead++;
        }
        if (freya_parser_at_reference(parser, ahead)) {
            prefix_reference = 1;
            ahead++;
        }
        if ((prefix_shadow || prefix_reference) &&
            peek_at(parser, ahead)->kind == FREYA_TOK_VARIABLE) {
        const FreyaToken *name;
        size_t i;
        for (i = 0; i <= ahead; i++) {
            advance(parser); /* prefix words and variable */
        }
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_VARIABLE,
                                     token->span);
        stmt->is_mutable = prefix_mutable;
        stmt->is_shadow = prefix_shadow;
        stmt->is_reference = prefix_reference;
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
    }
    if (freya_parser_at_reference(parser, 0) &&
        peek_at(parser, 1)->kind == FREYA_TOK_MUTABLE) {
        freya_parser_error_ex(
            parser, token->span, FREYA_DIAG_PARSE_UNEXPECTED,
            "'REFERENCE MUTABLE VARIABLE' is not a binding form",
            "write 'MUTABLE REFERENCE VARIABLE name: TYPE = place'",
            "a rebindable alias is written 'mutable reference "
            "variable name: type = place'");
        advance(parser); /* reference; mutable variable case follows */
        return freya_parser_parse_stmt(parser);
    }
    switch (token->kind) {
    case FREYA_TOK_VARIABLE:
    case FREYA_TOK_MUTABLE: {
        const FreyaToken *name;
        int is_mutable = 0;
        advance(parser);
        if (token->kind == FREYA_TOK_MUTABLE) {
            is_mutable = 1;
            if (!match(parser, FREYA_TOK_VARIABLE)) {
                freya_parser_error_ex(
                    parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                    "expected 'VARIABLE' after 'MUTABLE'",
                    "write 'MUTABLE VARIABLE name: TYPE = value'",
                    "expected 'VARIABLE' after 'MUTABLE', found a "
                    "binding name");
            }
        }
        stmt = freya_parser_new_stmt(parser, FREYA_STMT_VARIABLE,
                                     token->span);
        stmt->is_mutable = is_mutable;
        if (freya_parser_reference_prefix_ahead(parser) &&
            !check(parser, FREYA_TOK_LPAREN)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_UNEXPECTED,
                "'VARIABLE reference' is not a binding form",
                "write 'REFERENCE VARIABLE name: TYPE = place', or "
                "'MUTABLE REFERENCE VARIABLE name: TYPE = place' "
                "for a rebindable alias",
                "a reference binding is written 'reference variable "
                "name: type = place'");
            advance(parser); /* reference */
            stmt->is_reference = 1;
        }
        if (match(parser, FREYA_TOK_LPAREN)) {
            /* Destructuring: variable (a: integer, _: string) = tuple */
            skip_newlines(parser);
            for (;;) {
                const FreyaToken *binding_name;
                FreyaBinding binding;
                int binding_mutable = 0;
                int binding_shadow = 0;
                int binding_reference = 0;
                {
                    size_t ahead = 0;
                    if (peek_at(parser, ahead)->kind ==
                        FREYA_TOK_MUTABLE) {
                        ahead++;
                    }
                    if (at_word(parser, ahead, "SHADOW") &&
                        peek_at(parser, ahead + 1)->kind ==
                            FREYA_TOK_IDENT) {
                        ahead++;
                    }
                    if (freya_parser_at_reference(parser, ahead) &&
                        peek_at(parser, ahead + 1)->kind ==
                            FREYA_TOK_IDENT) {
                        ahead++;
                    }
                    if (ahead > 0 &&
                        peek_at(parser, ahead)->kind ==
                            FREYA_TOK_IDENT) {
                        if (check(parser, FREYA_TOK_MUTABLE)) {
                            advance(parser); /* mutable */
                            binding_mutable = 1;
                        }
                        binding_shadow = match_word(parser, "SHADOW");
                        if (freya_parser_reference_prefix_ahead(parser)) {
                            advance(parser); /* reference */
                            binding_reference = 1;
                        }
                    }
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
                        binding.type = NULL; /* inferred */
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
            freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' before the initializer");
            skip_newlines(parser);
            stmt->expr = freya_parser_parse_expr_otherwise(parser);
            freya_parser_expect_statement_end(parser);
            return stmt;
        }
        name = freya_parser_expect(parser, FREYA_TOK_IDENT, "a variable name");
        stmt->name = name->text;
        stmt->name_span = name->span;
        if (check(parser, FREYA_TOK_ASSIGN)) {
            stmt->declared = NULL; /* inferred from initializer */
            stmt->annotation_missing = 1;
        } else {
            freya_parser_expect(parser, FREYA_TOK_COLON, "':' after the variable name");
            stmt->declared = freya_parser_parse_type(parser);
        }
        freya_parser_expect(parser, FREYA_TOK_ASSIGN, "'=' before the initializer");
        skip_newlines(parser);
        stmt->expr = freya_parser_parse_expr_otherwise(parser);
        freya_parser_expect_statement_end(parser);
        return stmt;
    }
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
        {
            /* Modifier order: mutable, shadow, reference,
               variable. Consume mutable and shadow here when
               the full prefix is well formed; the chain below
               handles reference, variable, and the error
               forms. */
            size_t ahead = 0;
            int prefix_mutable = 0;
            int prefix_shadow = 0;
            if (peek_at(parser, ahead)->kind == FREYA_TOK_MUTABLE) {
                prefix_mutable = 1;
                ahead++;
            }
            if (at_word(parser, ahead, "SHADOW") &&
                peek_at(parser, ahead + 1)->kind == FREYA_TOK_IDENT) {
                prefix_shadow = 1;
                ahead++;
            }
            if (prefix_shadow) {
                if (prefix_mutable) {
                    advance(parser); /* mutable */
                    stmt->is_mutable = 1;
                }
                advance(parser); /* shadow */
                stmt->is_shadow = 1;
            }
        }
        if (stmt->is_shadow && freya_parser_reference_prefix_ahead(parser)) {
            advance(parser); /* reference */
            stmt->is_reference = 1;
        } else if (stmt->is_shadow && stmt->is_mutable &&
                   check(parser, FREYA_TOK_VARIABLE)) {
            advance(parser); /* variable */
        } else if (check(parser, FREYA_TOK_MUTABLE) &&
            freya_parser_at_reference(parser, 1) &&
            peek_at(parser, 2)->kind == FREYA_TOK_IDENT) {
            advance(parser); /* mutable */
            advance(parser); /* reference */
            stmt->is_mutable = 1;
            stmt->is_reference = 1;
        } else if (freya_parser_reference_prefix_ahead(parser)) {
            advance(parser); /* reference */
            stmt->is_reference = 1;
        } else if (check(parser, FREYA_TOK_MUTABLE)) {
            advance(parser);
            stmt->is_mutable = 1;
            if (!match(parser, FREYA_TOK_VARIABLE)) {
                freya_parser_error_ex(
                    parser, peek(parser)->span, FREYA_DIAG_PARSE_EXPECTED,
                    "expected 'VARIABLE' after 'MUTABLE'",
                    "write 'FOR MUTABLE VARIABLE name: TYPE IN iterable:'",
                    "expected 'VARIABLE' after 'MUTABLE', found a loop "
                    "variable name");
            }
        } else if (check(parser, FREYA_TOK_VARIABLE)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_UNEXPECTED,
                "'VARIABLE' alone does not make a loop variable mutable",
                "write 'FOR MUTABLE VARIABLE name: TYPE IN iterable:' "
                "for a mutable loop variable, or 'for name: type "
                "in iterable:' for an immutable one",
                "a bare 'VARIABLE' loop variable is not valid; loop "
                "variables are immutable unless declared "
                "'MUTABLE VARIABLE'");
            advance(parser);
            stmt->is_mutable = 1;
        }
        if (!stmt->is_reference &&
            freya_parser_reference_prefix_ahead(parser)) {
            freya_parser_error_ex(
                parser, peek(parser)->span, FREYA_DIAG_PARSE_UNEXPECTED,
                "'MUTABLE VARIABLE REFERENCE' is not a loop form",
                "write 'for mutable reference name: type in "
                "iterable:'",
                "a reference loop variable is written 'for "
                "reference name: type in iterable:' or 'for mutable "
                "reference name: type in iterable:'");
            advance(parser); /* reference */
            stmt->is_reference = 1;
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
        if (at_word(parser, 0, "SHADOW") &&
            peek_at(parser, 1)->kind == FREYA_TOK_IDENT) {
            advance(parser); /* shadow */
            stmt->is_shadow = 1;
        }
        name = freya_parser_expect(parser, FREYA_TOK_IDENT,
                                   "a resource name after 'USING'");
        stmt->name = name->text;
        stmt->name_span = name->span;
        stmt->is_mutable = 1; /* close takes mutable variable self */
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

