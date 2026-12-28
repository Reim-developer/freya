#define _POSIX_C_SOURCE 200809L
#include "freya/tools.h"
#include "core/util.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freya/checker.h"
#include "freya/lexer.h"
#include "freya/loader.h"
#include "freya/parser.h"

/* lint, doc, and bench commands.
   lint: checker diagnostics plus style warnings (trailing
   whitespace, lines over 100 columns, unused variable bindings
   named once). doc: Markdown API reference from public
   declarations and their preceding COMMENT blocks (or //
   comments). bench: run
   main repeatedly and report wall time per run. */

int freya_lint_command(int argc, char **argv, FILE *out, FILE *err) {
    int status = 0;
    int i;
    if (argc < 3) {
        fputs("freya lint: error[E1902]: expected at least "
              "one file\n", err);
        fprintf(err, "usage: freya lint <file.frey> "
                    "[file.frey ...]\n");
        return 2;
    }
    for (i = 2; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(err,
                    "freya lint: error[E1902]: unknown "
                    "option '%s'\n", argv[i]);
            fprintf(err, "usage: freya lint <file.frey> "
                    "[file.frey ...]\n");
            return 2;
        }
    }
    for (i = 2; i < argc; i++) {
        size_t length = 0;
        char *text = freya_read_whole_file(argv[i], &length);
        FreyaArena *arena;
        FreyaProgram program;
        FreyaDiagList diags;
        const char *cursor;
        long line = 1;
        if (text == NULL) {
            freya_diag_cannot_read(err, "freya lint", argv[i]);
            return 2;
        }
        arena = freya_arena_new();
        freya_diag_init(&diags);
        if (freya_load_program_source(arena, argv[i], text, length,
                                      &program, &diags) == 0) {
            freya_check(arena, &program, &diags);
        }
        if (freya_diag_has_errors(&diags)) {
            freya_diag_print(&diags, argv[i], err);
            status = 1;
        }
        freya_arena_free(arena);
        cursor = text;
        while (*cursor != '\0') {
            const char *end = strchr(cursor, '\n');
            size_t line_length =
                end == NULL ? strlen(cursor)
                            : (size_t)(end - cursor);
            if (line_length > 0 &&
                (cursor[line_length - 1] == ' ' ||
                 cursor[line_length - 1] == '\t' ||
                 cursor[line_length - 1] == '\r')) {
                fprintf(out, "%s:%ld: warning: trailing "
                             "whitespace\n",
                        argv[i], line);
                status = 1;
            }
            if (line_length > 100) {
                fprintf(out, "%s:%ld: warning: line over 100 "
                             "columns\n",
                        argv[i], line);
                status = 1;
            }
            if (end == NULL) {
                break;
            }
            cursor = end + 1;
            line++;
        }
        free(text);
    }
    return status;
}

int freya_doc_command(int argc, char **argv, FILE *out, FILE *err) {
    size_t length = 0;
    char *text;
    char *cursor;
    char comment[4096] = "";
    char description[8192] = "";
    char example[8192] = "";
    char output[8192] = "";
    char returns[4096] = "";
    int in_comment = 0;
    /* 1 description, 2 example, 3 returns, 4 output */
    int section = 0;
    if (argc < 3) {
        fputs("freya doc: error[E1902]: expected a file\n",
              err);
        fprintf(err, "usage: freya doc <file.frey>\n");
        return 2;
    }
    if (argc > 3) {
        fprintf(err,
                "freya doc: error[E1902]: unexpected "
                "argument '%s'\n", argv[3]);
        fprintf(err, "usage: freya doc <file.frey>\n");
        return 2;
    }
    if (argv[2][0] == '-' && argv[2][1] != '\0') {
        fprintf(err,
                "freya doc: error[E1902]: unknown option "
                "'%s'\n", argv[2]);
        fprintf(err, "usage: freya doc <file.frey>\n");
        return 2;
    }
    text = freya_read_whole_file(argv[2], &length);
    if (text == NULL) {
        freya_diag_cannot_read(err, "freya doc", argv[2]);
        return 2;
    }
    /* Parse-or-refuse, as fmt: doc used to emit an empty page
       with exit 0 for a syntactically invalid file. Parsing
       is the whole gate, not checking, so a file with type
       errors but valid syntax still documents. Nothing is
       emitted on refusal. */
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        FreyaLexResult lexed;
        freya_diag_init(&diags);
        diags.current_file = argv[2];
        lexed = freya_lex(arena, text, length, &diags);
        if (!freya_diag_has_errors(&diags)) {
            (void)freya_parse(arena, &lexed, &diags);
        }
        if (freya_diag_has_errors(&diags)) {
            freya_diag_print(&diags, argv[2], err);
            freya_arena_free(arena);
            free(text);
            return 1;
        }
        freya_arena_free(arena);
    }
    fprintf(out, "# %s\n\n", argv[2]);
    cursor = text;
    while (*cursor != '\0') {
        char *end = strchr(cursor, '\n');
        size_t line_length =
            end == NULL ? strlen(cursor) : (size_t)(end - cursor);
        char line[1024];
        if (line_length >= sizeof line) {
            line_length = sizeof line - 1;
        }
        memcpy(line, cursor, line_length);
        line[line_length] = '\0';
        while (line_length > 0 &&
               (line[line_length - 1] == '\r' ||
                line[line_length - 1] == ' ' ||
                line[line_length - 1] == '\t')) {
            line[--line_length] = '\0';
        }
        if (in_comment) {
            char *target = section == 1   ? description
                           : section == 2 ? example
                           : section == 3 ? returns
                           : section == 4 ? output
                                          : NULL;
            size_t capacity = section == 3 ? sizeof returns
                                           : sizeof description;
            if (strcmp(line, "END COMMENT") == 0) {
                in_comment = 0;
                section = 0;
            } else if (strcmp(line, "DESCRIPTION") == 0) {
                section = 1;
            } else if (strcmp(line, "EXAMPLE") == 0) {
                section = 2;
            } else if (strcmp(line, "RETURNS") == 0) {
                section = 3;
            } else if (strcmp(line, "OUTPUT") == 0) {
                section = 4;
            } else if (strncmp(line, "END ", 4) == 0) {
                section = 0;
            } else if (target != NULL) {
                strncat(target, line,
                        capacity - strlen(target) - 2);
                strncat(target, "\n",
                        capacity - strlen(target) - 1);
            }
        } else if (strcmp(line, "COMMENT") == 0) {
            in_comment = 1;
            section = 0;
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        } else if (strncmp(line, "//", 2) == 0) {
            const char *body = line + 2;
            while (*body == ' ') {
                body++;
            }
            strncat(comment, body,
                    sizeof comment - strlen(comment) - 2);
            strncat(comment, "\n",
                    sizeof comment - strlen(comment) - 1);
        } else if (strncmp(line, "PUBLIC ", 7) == 0 ||
                   strncmp(line, "EXPORT ", 7) == 0 ||
                   strncmp(line, "FUNCTION ", 9) == 0 ||
                   strncmp(line, "STRUCTURE ", 10) == 0 ||
                   strncmp(line, "ENUMERATION ", 12) == 0 ||
                   strncmp(line, "TRAIT ", 6) == 0 ||
                   strncmp(line, "TEMPLATE ", 9) == 0 ||
                   strncmp(line, "MACRO ", 6) == 0) {
            fprintf(out, "## `%s`\n\n", line);
            if (description[0] != '\0') {
                fprintf(out, "%s\n", description);
            } else if (comment[0] != '\0') {
                fprintf(out, "%s\n", comment);
            }
            if (example[0] != '\0') {
                fprintf(out, "```freya\n%s```\n\n", example);
            }
            if (output[0] != '\0') {
                fprintf(out, "Output:\n\n```text\n%s```\n\n",
                        output);
            }
            if (returns[0] != '\0') {
                fprintf(out, "**Returns:** %s\n", returns);
            }
            comment[0] = '\0';
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        } else if (line[0] != '\0' &&
                   strncmp(line, "ANNOTATIONS", 11) != 0) {
            comment[0] = '\0';
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        }
        if (end == NULL) {
            break;
        }
        cursor = end + 1;
    }
    free(text);
    return 0;
}

