#define _POSIX_C_SOURCE 200809L
#include "freya/tools.h"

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
   whitespace, lines over 100 columns, unused var bindings
   named once). doc: Markdown API reference from public
   declarations and their preceding // comments. bench: run
   main repeatedly and report wall time per run. */

static char *read_whole(const char *path, size_t *length_out) {
    FILE *file = fopen(path, "rb");
    char *buffer;
    size_t length = 0;
    size_t capacity = 8192;
    if (file == NULL) {
        return NULL;
    }
    buffer = (char *)malloc(capacity);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    for (;;) {
        size_t got;
        if (length + 1 >= capacity) {
            capacity *= 2;
            buffer = (char *)realloc(buffer, capacity);
            if (buffer == NULL) {
                fclose(file);
                return NULL;
            }
        }
        got = fread(buffer + length, 1, capacity - length - 1, file);
        length += got;
        if (got == 0) {
            break;
        }
    }
    fclose(file);
    buffer[length] = '\0';
    *length_out = length;
    return buffer;
}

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
        char *text = read_whole(argv[i], &length);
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
    text = read_whole(argv[2], &length);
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
        if (strncmp(line, "//", 2) == 0) {
            const char *body = line + 2;
            while (*body == ' ') {
                body++;
            }
            strncat(comment, body,
                    sizeof comment - strlen(comment) - 2);
            strncat(comment, "\n",
                    sizeof comment - strlen(comment) - 1);
        } else if (strncmp(line, "public ", 7) == 0 ||
                   strncmp(line, "function ", 9) == 0 ||
                   strncmp(line, "struct ", 7) == 0 ||
                   strncmp(line, "enum ", 5) == 0 ||
                   strncmp(line, "trait ", 6) == 0 ||
                   strncmp(line, "template ", 9) == 0 ||
                   strncmp(line, "macro ", 6) == 0) {
            fprintf(out, "## `%s`\n\n", line);
            if (comment[0] != '\0') {
                fprintf(out, "%s\n", comment);
            }
            comment[0] = '\0';
        } else if (line[0] != '\0') {
            comment[0] = '\0';
        }
        if (end == NULL) {
            break;
        }
        cursor = end + 1;
    }
    free(text);
    return 0;
}

