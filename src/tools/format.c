#include <stdlib.h>
#include "core/util.h"
#include <string.h>

#include "freya/lexer.h"
#include "freya/parser.h"
#include "freya/tools.h"
#include "tools/format_internal.h"

#define FORMAT_WIDTH 100
#define FORMAT_TAB_WIDTH 4

/* Token-based formatter. The lexer already knows every token's
   exact source span, so formatting re-emits the original token
   text (literals, string interpolations, and number suffixes are
   byte-identical) with canonical spacing and indentation, and
   recovers comments from the gaps between tokens.

   Reflow groups each logical statement across physical lines --
   brackets opened inside it, a trailing binary operator or
   assignment, and a leading .method continue it, while a block
   colon ends it -- then joins split lines that fit and wraps
   lines past FORMAT_WIDTH columns. Wrapping breaks only where
   the parser skips newlines: after a binary operator or
   assignment, after a comma inside brackets, or before a
   method/field dot, never inside a string, an interpolation, a
   generic argument list, or after a match colon. A comment or a
   blank line inside a statement forces a break and stays
   attached to the segment it followed; a segment with no legal
   break point stays long. The formatted token stream is the
   original modulo newlines, so behavior is preserved, and every
   decision depends only on the statement's tokens, its forced
   breaks, and its indent, so formatting is idempotent.

   Indentation follows block depth: a statement ending in a
   block-opening colon indents its body one tab, its END line
   aligns with the opener at every depth, ELSE aligns with
   its opener, and continuation lines indent one more tab
   than their statement. Blank lines are canonical around
   blocks, declarations, and logic groups: one blank line
   separates sibling declarations, a COMMENT or ANNOTATIONS
   prefix from what precedes it, a completed block from the
   next sibling, a variable-declaration group from the
   statement before or after it, a control header or match
   arm from a preceding simple statement, and a RETURN,
   YIELD, BREAK, or CONTINUE from what precedes it; no
   blank line stands after an opener, before END or ELSE,
   between consecutive variable declarations, or between
   an attached prefix or standalone comment and the
   statement it introduces. Other author blank lines
   collapse to one and stay. */

/* What the previous emitted statement was, for canonical
   blank lines. An attached prefix is a COMMENT block or a
   closed ANNOTATIONS block: its declaration follows with no
   blank line. */
typedef enum {
    PREV_NONE,
    PREV_OTHER,
    PREV_VARIABLE,
    PREV_OPENER,
    PREV_END,
    PREV_DECLARATION,
    PREV_ATTACHED,
    PREV_ANNOTATIONS,
    PREV_STANDALONE_COMMENT,
    PREV_HEADER_COMMENT
} FreyaFormatPrevious;

static int statement_is_declaration(const FreyaToken *tokens,
                                    size_t count) {
    size_t at = 0;
    while (at < count &&
           (tokens[at].kind == FREYA_TOK_PUBLIC ||
            tokens[at].kind == FREYA_TOK_PRIVATE ||
            tokens[at].kind == FREYA_TOK_EXPORT ||
            tokens[at].kind == FREYA_TOK_GENERATOR ||
            tokens[at].kind == FREYA_TOK_ASYNC ||
            tokens[at].kind == FREYA_TOK_UNSAFE ||
            freya_format_ident_is(&tokens[at], "GENERIC") ||
            freya_format_ident_is(&tokens[at], "NATIVE") ||
            freya_format_ident_is(&tokens[at], "FOREIGN"))) {
        at++;
    }
    if (at >= count) {
        return 0;
    }
    return tokens[at].kind == FREYA_TOK_FUNCTION ||
           tokens[at].kind == FREYA_TOK_STRUCT ||
           tokens[at].kind == FREYA_TOK_ENUM ||
           tokens[at].kind == FREYA_TOK_TRAIT ||
           tokens[at].kind == FREYA_TOK_IMPLEMENT ||
           tokens[at].kind == FREYA_TOK_TYPE ||
           freya_format_ident_is(&tokens[at], "CLASS") ||
           freya_format_ident_is(&tokens[at], "PROPERTY") ||
           freya_format_ident_is(&tokens[at], "CONSTRUCTOR") ||
           freya_format_ident_is(&tokens[at], "TEST") ||
           freya_format_ident_is(&tokens[at], "SETUP") ||
           freya_format_ident_is(&tokens[at], "TEARDOWN");
}

/* A variable declaration carries its binding modes before
   VARIABLE, with SHADOW after the modes when present; a
   destructuring declaration starts at VARIABLE itself. */
static int statement_is_variable(const FreyaToken *tokens,
                                 size_t count) {
    size_t at = 0;
    while (at < count &&
           (tokens[at].kind == FREYA_TOK_MUTABLE ||
            freya_format_ident_is(&tokens[at], "IMMUTABLE") ||
            freya_format_ident_is(&tokens[at], "VALUE") ||
            freya_format_ident_is(&tokens[at], "REFERENCE") ||
            freya_format_ident_is(&tokens[at], "SHADOW"))) {
        at++;
    }
    return at < count &&
           tokens[at].kind == FREYA_TOK_VARIABLE;
}

/* The same classification over the element stream, for a
   standalone comment: the comment takes the group of the
   statement it introduces, so a comment between two
   variable declarations does not split their group. */
static int elements_start_variable(
    const FreyaFormatElements *elements, size_t at) {
    while (at < elements->count &&
           elements->items[at].is_comment) {
        at++;
    }
    while (at < elements->count &&
           !elements->items[at].is_comment &&
           (elements->items[at].token->kind ==
                FREYA_TOK_MUTABLE ||
            freya_format_ident_is(elements->items[at].token,
                                  "IMMUTABLE") ||
            freya_format_ident_is(elements->items[at].token,
                                  "VALUE") ||
            freya_format_ident_is(elements->items[at].token,
                                  "REFERENCE") ||
            freya_format_ident_is(elements->items[at].token,
                                  "SHADOW"))) {
        at++;
    }
    return at < elements->count &&
           !elements->items[at].is_comment &&
           elements->items[at].token->kind ==
               FREYA_TOK_VARIABLE;
}

/* The first token after any standalone comments, for the
   same lookahead: a comment before an exit statement, a
   control header, or a declaration carries that
   statement's group boundary before itself. */
static const FreyaToken *elements_first_token(
    const FreyaFormatElements *elements, size_t at) {
    while (at < elements->count &&
           elements->items[at].is_comment) {
        at++;
    }
    return at < elements->count ? elements->items[at].token
                                : NULL;
}

static int elements_start_exit(
    const FreyaFormatElements *elements, size_t at) {
    const FreyaToken *token = elements_first_token(elements, at);
    return token != NULL &&
           (token->kind == FREYA_TOK_RETURN ||
            token->kind == FREYA_TOK_YIELD ||
            token->kind == FREYA_TOK_BREAK ||
            token->kind == FREYA_TOK_CONTINUE);
}

static int elements_start_control(
    const FreyaFormatElements *elements, size_t at) {
    const FreyaToken *token = elements_first_token(elements, at);
    return token != NULL &&
           (token->kind == FREYA_TOK_IF ||
            token->kind == FREYA_TOK_WHILE ||
            token->kind == FREYA_TOK_FOR ||
            token->kind == FREYA_TOK_MATCH ||
            token->kind == FREYA_TOK_USING ||
            token->kind == FREYA_TOK_DEFER ||
            freya_format_ident_is(token, "SELECT") ||
            freya_format_ident_is(token, "CASE") ||
            freya_format_ident_is(token, "DEFAULT"));
}

/* A control header opens a logic group of its own. Match and
   select arms are classified by their parent block at the
   call site; declaration headers keep the declaration rule. */
static int statement_is_control(const FreyaToken *tokens,
                                size_t count, size_t head,
                                int is_header) {
    if (!is_header || head >= count) {
        return 0;
    }
    return tokens[head].kind == FREYA_TOK_IF ||
           tokens[head].kind == FREYA_TOK_WHILE ||
           tokens[head].kind == FREYA_TOK_FOR ||
           tokens[head].kind == FREYA_TOK_MATCH ||
           tokens[head].kind == FREYA_TOK_USING ||
           tokens[head].kind == FREYA_TOK_DEFER ||
           freya_format_ident_is(&tokens[head], "SELECT");
}

/* Whether one blank line stands before the current statement.
   Author blank lines survive except where the canonical
   layout forbids one; declarations, attached prefixes,
   completed blocks, logic-group boundaries, and exit
   statements force one. Consecutive variable declarations
   form one group, so an author blank line between them is
   removed. A standalone comment attaches to what follows
   it, so no blank line stands between the two. */
static int blank_line_before(FreyaFormatPrevious previous,
                             int author_blank, int is_end_or_else,
                             int is_attached_prefix,
                             int is_declaration, int is_variable,
                             int is_exit, int is_control) {
    if (previous == PREV_NONE || is_end_or_else ||
        previous == PREV_OPENER || previous == PREV_ATTACHED ||
        previous == PREV_ANNOTATIONS) {
        return 0;
    }
    if (previous == PREV_STANDALONE_COMMENT) {
        return 0;
    }
    if (previous == PREV_HEADER_COMMENT) {
        return author_blank;
    }
    if (previous == PREV_VARIABLE && is_variable) {
        return 0;
    }
    if (is_attached_prefix || is_declaration ||
        previous == PREV_END || previous == PREV_DECLARATION) {
        return 1;
    }
    if (previous == PREV_VARIABLE && !is_variable) {
        return 1;
    }
    if (is_variable && previous == PREV_OTHER) {
        return 1;
    }
    if (is_exit) {
        return 1;
    }
    if (is_control && previous == PREV_OTHER) {
        return 1;
    }
    return author_blank;
}

char *freya_format_source(FreyaArena *arena, const char *source,
                          size_t length, FreyaDiagList *diags) {
    FreyaLexResult lexed = freya_lex(arena, source, length, diags);
    const FreyaToken *tokens =
        (const FreyaToken *)lexed.tokens.items;
    size_t token_count = lexed.tokens.count;
    FreyaFormatElements elements;
    FreyaFormatBlockStack stack;
    FreyaFormatBuffer out;
    size_t at = 0;
    int bracket_depth = 0;
    int wrote = 0;
    int annotations_depth = 0;
    FreyaFormatPrevious previous = PREV_NONE;
    memset(&stack, 0, sizeof stack);
    memset(&out, 0, sizeof out);
    if (freya_diag_has_errors(diags)) {
        return NULL;
    }
    /* Parse-or-refuse: lexing alone let fmt succeed on
       syntactically invalid files, rewrite garbage in place,
       and report --check green on unparseable code. Parsing
       is the whole gate, not checking: the formatter is
       token-based, so a file with type errors or unresolved
       imports but valid syntax still formats, as with
       rustfmt; lint owns checker diagnostics. */
    (void)freya_parse(arena, &lexed, diags);
    if (freya_diag_has_errors(diags)) {
        return NULL;
    }
    freya_format_build_elements(source, length, tokens, token_count, &elements);
    if (elements.failed) {
        free(elements.items);
        return NULL;
    }
    while (at < elements.count) {
        const FreyaFormatElement *element = &elements.items[at];
        FreyaFormatStatement stmt;
        int rel_bracket = 0;
        int array_depth = 0;
        int stmt_indent;
        size_t head;
        FreyaTokenKind first;
        int is_header;
        int author_blank;
        int is_comment_block;
        int is_annotations_header;
        int is_annotations_entry;
        int is_annotations_end;
        int is_declaration;
        int is_variable;
        int is_exit;
        int is_control;
        if (element->is_comment) {
            /* A standalone comment between statements. Trailing
               comments are consumed by their statement. */
            if (wrote &&
                blank_line_before(
                    previous, element->blank_before, 0, 0, 0,
                    elements_start_variable(&elements, at + 1),
                    elements_start_exit(&elements, at + 1),
                    elements_start_control(&elements, at + 1))) {
                freya_format_buffer_append_character(&out, '\n');
            }
            freya_format_buffer_append_indent(
                &out, (int)stack.count * FORMAT_INDENT_UNIT);
            freya_format_buffer_append(&out, element->comment,
                          element->comment_length);
            freya_format_buffer_append_character(&out, '\n');
            previous = wrote ? PREV_STANDALONE_COMMENT
                             : PREV_HEADER_COMMENT;
            wrote = 1;
            at++;
            continue;
        }
        author_blank = element->blank_before;
        memset(&stmt, 0, sizeof stmt);
        /* Collect one logical statement. */
        for (;;) {
            const FreyaFormatElement *token_element = &elements.items[at];
            size_t next;
            freya_format_statement_push_token(&stmt, token_element->token);
            if (token_element->token->kind == FREYA_TOK_ARRAY) {
                size_t look = at + 1;
                size_t back = at;
                int named_end = 0;
                while (look < elements.count &&
                       elements.items[look].is_comment) {
                    look++;
                }
                /* END IMPLEMENT ARRAY names the receiver form;
                   it does not open an array literal. */
                while (back > 0 &&
                       elements.items[back - 1].is_comment) {
                    back--;
                }
                if (back > 0 &&
                    elements.items[back - 1].token->kind ==
                        FREYA_TOK_IMPLEMENT) {
                    size_t before = back - 1;
                    while (before > 0 &&
                           elements.items[before - 1].is_comment) {
                        before--;
                    }
                    named_end = before > 0 &&
                        elements.items[before - 1].token->kind ==
                            FREYA_TOK_END;
                }
                if (!named_end &&
                    (look >= elements.count ||
                     elements.items[look].token->kind !=
                         FREYA_TOK_OF)) {
                    array_depth++;
                }
            } else if (token_element->token->kind ==
                           FREYA_TOK_END &&
                       array_depth > 0) {
                array_depth--;
            }
            if (freya_format_is_open_bracket(token_element->token->kind)) {
                rel_bracket++;
            } else if (freya_format_is_close_bracket(token_element->token->kind)) {
                rel_bracket--;
            }
            at++;
            if (at < elements.count && elements.items[at].is_comment &&
                !elements.items[at].standalone) {
                freya_format_statement_push_event(&stmt, EVENT_TRAILING_COMMENT,
                                     &elements.items[at]);
                at++;
            }
            next = at;
            while (next < elements.count &&
                   elements.items[next].is_comment) {
                next++;
            }
            if (next >= elements.count) {
                break;
            }
            if (elements.items[next].line ==
                stmt.tokens[stmt.count - 1].span.line) {
                continue; /* same physical line */
            }
            if (array_depth == 0 &&
                !freya_format_statement_continues(&stmt, rel_bracket, bracket_depth,
                                     &stack,
                                     elements.items[next].token)) {
                break;
            }
            while (at < next) {
                if (elements.items[at].blank_before) {
                    freya_format_statement_push_event(&stmt, EVENT_BLANK_LINE, NULL);
                }
                freya_format_statement_push_event(&stmt, EVENT_STANDALONE_COMMENT,
                                     &elements.items[at]);
                at++;
            }
            if (elements.items[next].blank_before) {
                freya_format_statement_push_event(&stmt, EVENT_BLANK_LINE, NULL);
            }
        }
        if (stmt.failed || stack.failed) {
            free(stmt.tokens);
            free(stmt.events);
            free(elements.items);
            free(stack.items);
            free(out.data);
            return NULL;
        }
        head = freya_format_statement_head(stmt.tokens, stmt.count);
        first = stmt.tokens[head].kind;
        is_comment_block = stmt.count == 1 &&
                           stmt.tokens[0].kind ==
                               FREYA_TOK_COMMENT_BLOCK;
        is_annotations_header =
            first == FREYA_TOK_ANNOTATIONS &&
            stmt.count - head == 1;
        is_annotations_entry = annotations_depth > 0 &&
                               first != FREYA_TOK_END;
        is_annotations_end = annotations_depth > 0 &&
                             first == FREYA_TOK_END;
        is_declaration =
            statement_is_declaration(stmt.tokens, stmt.count);
        is_variable =
            statement_is_variable(stmt.tokens, stmt.count);
        is_exit = first == FREYA_TOK_RETURN ||
            first == FREYA_TOK_YIELD ||
            first == FREYA_TOK_BREAK ||
            first == FREYA_TOK_CONTINUE;
        if (first == FREYA_TOK_END || first == FREYA_TOK_ELSE) {
            /* END and ELSE align with their opener. */
            stmt_indent = (stack.count > 0
                               ? (int)stack.count - 1
                               : 0) *
                          FORMAT_INDENT_UNIT;
        } else {
            stmt_indent =
                (int)stack.count * FORMAT_INDENT_UNIT;
        }
        is_header = freya_format_is_block_colon(stmt.tokens, stmt.count, &stack,
                                   rel_bracket, bracket_depth);
        is_control =
            statement_is_control(stmt.tokens, stmt.count, head,
                                 is_header) ||
            (is_header && stack.count > 0 &&
             (stack.items[stack.count - 1] == BLOCK_MATCH ||
              stack.items[stack.count - 1] == BLOCK_SELECT));
        if (wrote &&
            blank_line_before(
                previous, author_blank,
                first == FREYA_TOK_END ||
                    first == FREYA_TOK_ELSE,
                is_comment_block || is_annotations_header,
                is_declaration, is_variable, is_exit,
                is_control)) {
            freya_format_buffer_append_character(&out, '\n');
        }
        if (is_comment_block && stmt.event_count == 0) {
            freya_format_emit_comment_block(&out, &stmt.tokens[0],
                                            stmt_indent);
        } else {
            freya_format_emit_statement(&out, source, &stmt,
                                        stmt_indent,
                                        bracket_depth);
        }
        wrote = 1;
        if (is_comment_block || is_annotations_end ||
            (stmt.count == 1 &&
             (first == FREYA_TOK_PUBLIC ||
              first == FREYA_TOK_PRIVATE ||
              first == FREYA_TOK_EXPORT))) {
            /* A visibility word alone on its line attaches to
               the COMMENT, ANNOTATIONS, or declaration that
               follows it. */
            previous = PREV_ATTACHED;
        } else if (is_annotations_header ||
                   is_annotations_entry) {
            previous = PREV_ANNOTATIONS;
        } else if (first == FREYA_TOK_END && !is_header) {
            previous = PREV_END;
        } else if (is_header || first == FREYA_TOK_ELSE) {
            previous = PREV_OPENER;
        } else if (is_declaration) {
            previous = PREV_DECLARATION;
        } else if (is_variable) {
            previous = PREV_VARIABLE;
        } else {
            previous = PREV_OTHER;
        }
        if (is_annotations_header) {
            annotations_depth++;
        } else if (is_annotations_end) {
            annotations_depth--;
        }
        bracket_depth += rel_bracket;
        if (bracket_depth < 0) {
            bracket_depth = 0;
        }
        /* Block nesting for the next statement. */
        if (first == FREYA_TOK_END) {
            if (stack.count > 0) {
                stack.count--;
            }
            if (is_header) {
                freya_format_block_push(&stack,
                           stack.count > 0 &&
                                   (stack.items[stack.count - 1] ==
                                        BLOCK_MATCH ||
                                    stack.items[stack.count - 1] ==
                                        BLOCK_SELECT)
                               ? BLOCK_ARM
                               : BLOCK_PLAIN);
            }
        } else if (first == FREYA_TOK_ANNOTATIONS &&
                   stmt.count - head == 1) {
            /* An ANNOTATIONS header alone on its line opens
               the block its entries indent under; the closing
               END pops it like any block. */
            freya_format_block_push(&stack, BLOCK_PLAIN);
        } else if (first == FREYA_TOK_ELSE) {
            /* The block stays open; only this header dedents. */
        } else if (is_header) {
            FreyaFormatBlockKind kind = BLOCK_PLAIN;
            if (first == FREYA_TOK_MATCH) {
                kind = BLOCK_MATCH;
            } else if (freya_format_ident_is(
                           &stmt.tokens[head], "SELECT") &&
                       head + 1 < stmt.count &&
                       stmt.tokens[head + 1].kind ==
                           FREYA_TOK_COLON) {
                kind = BLOCK_SELECT;
            } else if (stack.count > 0 &&
                       (stack.items[stack.count - 1] ==
                            BLOCK_MATCH ||
                        stack.items[stack.count - 1] ==
                            BLOCK_SELECT)) {
                kind = BLOCK_ARM;
            }
            freya_format_block_push(&stack, kind);
        }
        free(stmt.tokens);
        free(stmt.events);
        if (out.failed || stack.failed) {
            free(elements.items);
            free(stack.items);
            free(out.data);
            return NULL;
        }
    }
    free(elements.items);
    free(stack.items);
    if (out.count == 0) {
        freya_format_buffer_append_character(&out, '\n');
    }
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

int freya_fmt_command(int argc, char **argv, FILE *out, FILE *err) {
    int check_only = 0;
    int status = 0;
    int i;
    int files = 0;
    for (i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            check_only = 1;
        } else if (strcmp(argv[i], "--help") == 0 ||
                   strcmp(argv[i], "-h") == 0) {
            /* Normally intercepted by the CLI dispatch;
               kept so the tool entry is correct alone. */
            fputs("usage: freya fmt [--check] <file.frey> "
                  "[file.frey ...]\n\nFormat each file "
                  "into the canonical layout, in place. "
                  "With --check, write nothing, name each "
                  "unformatted file on stdout, and exit 1 "
                  "when any file is not formatted.\n", out);
            return 0;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(err, "freya fmt: error[E1902]: unknown option '%s'\n", argv[i]);
            fprintf(err, "usage: freya fmt [--check] "
                    "<file.frey> [file.frey ...]\n");
            return 2;
        }
    }
    for (i = 2; i < argc; i++) {
        const char *path = argv[i];
        size_t length = 0;
        char *source;
        char *formatted;
        FreyaArena *arena;
        FreyaDiagList diags;
        if (strcmp(path, "--check") == 0) {
            continue;
        }
        files++;
        source = freya_read_whole_file(path, &length);
        if (source == NULL) {
            freya_diag_cannot_read(err, "freya fmt", path);
            status = 2;
            continue;
        }
        arena = freya_arena_new();
        freya_diag_init(&diags);
        formatted = freya_format_source(arena, source, length, &diags);
        if (formatted == NULL) {
            freya_diag_print(&diags, path, err);
            if (status == 0) {
                status = 1;
            }
        } else if (strcmp(formatted, source) != 0) {
            if (check_only) {
                fprintf(out, "%s\n", path);
                if (status == 0) {
                    status = 1;
                }
            } else {
                FILE *file = fopen(path, "wb");
                if (file == NULL ||
                    fwrite(formatted, 1, strlen(formatted), file) !=
                        strlen(formatted) ||
                    fclose(file) != 0) {
                    fprintf(err, "freya: error[E1105]: cannot write '%s'\n", path);
                    status = 2;
                }
            }
        }
        free(formatted);
        free(source);
        freya_arena_free(arena);
    }
    if (files == 0) {
        fputs("freya fmt: error[E1902]: expected at least one file\n", err);
        fprintf(err, "usage: freya fmt [--check] "
                    "<file.frey> [file.frey ...]\n");
        return 2;
    }
    return status;
}
