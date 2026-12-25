#include <stdlib.h>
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
   block-opening colon indents the next statement, end, else,
   and elif dedent, and continuation lines indent one more tab
   than their statement. */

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
    int concise = 0;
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
    {
        /* Concise mode is per file and explicit in the header;
           the formatter must preserve its adjacency rules. */
        size_t probe = 0;
        while (probe < token_count &&
               tokens[probe].kind == FREYA_TOK_NEWLINE) {
            probe++;
        }
        if (probe + 3 < token_count &&
            tokens[probe].kind == FREYA_TOK_IDENT &&
            tokens[probe].text != NULL &&
            strcmp(tokens[probe].text, "enable") == 0 &&
            tokens[probe + 1].kind == FREYA_TOK_COLON &&
            tokens[probe + 2].kind == FREYA_TOK_IDENT &&
            tokens[probe + 2].text != NULL &&
            strcmp(tokens[probe + 2].text, "concise") == 0 &&
            tokens[probe + 3].kind == FREYA_TOK_SEMICOLON) {
            concise = 1;
        }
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
        int stmt_indent;
        size_t head;
        FreyaTokenKind first;
        int is_header;
        if (element->is_comment) {
            /* A standalone comment between statements. Trailing
               comments are consumed by their statement. */
            if (wrote && element->blank_before) {
                freya_format_buffer_append_char(&out, '\n');
            }
            freya_format_buffer_append_tabs(&out, (int)stack.count);
            freya_format_buffer_append(&out, element->comment,
                          element->comment_length);
            freya_format_buffer_append_char(&out, '\n');
            wrote = 1;
            at++;
            continue;
        }
        if (wrote && element->blank_before) {
            freya_format_buffer_append_char(&out, '\n');
        }
        memset(&stmt, 0, sizeof stmt);
        /* Collect one logical statement. */
        for (;;) {
            const FreyaFormatElement *token_element = &elements.items[at];
            size_t next;
            freya_format_statement_push_token(&stmt, token_element->token);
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
            if (!freya_format_statement_continues(&stmt, rel_bracket, bracket_depth,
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
        if (first == FREYA_TOK_END || first == FREYA_TOK_ELSE ||
            first == FREYA_TOK_ELIF) {
            stmt_indent = stack.count > 0 ? (int)stack.count - 1 : 0;
        } else {
            stmt_indent = (int)stack.count;
        }
        is_header = freya_format_is_block_colon(stmt.tokens, stmt.count, &stack,
                                   rel_bracket, bracket_depth);
        freya_format_emit_statement(&out, source, &stmt, stmt_indent,
                       bracket_depth, concise);
        wrote = 1;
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
        } else if (first == FREYA_TOK_ELSE ||
                   first == FREYA_TOK_ELIF) {
            /* The block stays open; only this header dedents. */
        } else if (is_header) {
            FreyaFormatBlockKind kind = BLOCK_PLAIN;
            if (first == FREYA_TOK_MATCH) {
                kind = BLOCK_MATCH;
            } else if (freya_format_ident_is(
                           &stmt.tokens[head], "select") &&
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
        freya_format_buffer_append_char(&out, '\n');
    }
    if (out.failed) {
        free(out.data);
        return NULL;
    }
    return out.data;
}

static char *read_entire_file(const char *path, size_t *length_out) {
    FILE *file = fopen(path, "rb");
    char *data = NULL;
    size_t count = 0;
    size_t capacity = 0;
    if (file == NULL) {
        return NULL;
    }
    for (;;) {
        size_t got;
        if (count + 4096 + 1 > capacity) {
            size_t grown_capacity =
                capacity == 0 ? 8192 : capacity * 2;
            char *grown =
                (char *)realloc(data, grown_capacity);
            if (grown == NULL) {
                free(data);
                fclose(file);
                return NULL;
            }
            data = grown;
            capacity = grown_capacity;
        }
        got = fread(data + count, 1, 4096, file);
        count += got;
        if (got < 4096) {
            if (ferror(file)) {
                free(data);
                fclose(file);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    data[count] = '\0';
    *length_out = count;
    return data;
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
        source = read_entire_file(path, &length);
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
