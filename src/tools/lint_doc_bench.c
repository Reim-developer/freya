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
   declarations and public members and their preceding
   COMMENT blocks (or // comments). bench: run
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

/* One documented declaration or member as Markdown: the
   heading, the DESCRIPTION (or the // comment text), the
   EXAMPLE as a fenced block, its OUTPUT under its label,
   and the RETURNS prose. */
static void doc_emit(FILE *out, int level, const char *heading,
                     const char *description,
                     const char *comment, const char *example,
                     const char *output,
                     int output_without_trailing_newline,
                     const char *returns) {
    fprintf(out, "%s `%s`\n\n", level == 2 ? "##" : "###",
            heading);
    if (description[0] != '\0') {
        fprintf(out, "%s\n", description);
    } else if (comment[0] != '\0') {
        fprintf(out, "%s\n", comment);
    }
    if (example[0] != '\0') {
        fprintf(out, "```freya\n%s```\n\n", example);
    }
    if (output[0] != '\0') {
        fprintf(out,
                output_without_trailing_newline
                    ? "Output (without trailing newline):\n\n"
                      "```text\n%s```\n\n"
                    : "Output:\n\n```text\n%s```\n\n",
                output);
    }
    if (returns[0] != '\0') {
        fprintf(out, "**Returns:** %s\n", returns);
    }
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
    int output_without_trailing_newline = 0;
    size_t comment_indent = 0;
    int in_annotations = 0;
    /* The container a member line belongs to: whether it
       is public (an implement block's methods are its
       public surface) and whether it is an enumeration,
       whose variants declare no visibility. */
    int container_public = 0;
    int in_enum = 0;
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
        /* A member declaration and its COMMENT block are
           indented with the member; trimmed is the line
           without that indent. */
        const char *trimmed = line;
        int indented = line[0] == ' ' || line[0] == '\t';
        while (*trimmed == ' ' || *trimmed == '\t') {
            trimmed++;
        }
        if (in_comment) {
            char *target = section == 1   ? description
                           : section == 2 ? example
                           : section == 3 ? returns
                           : section == 4 ? output
                                          : NULL;
            size_t capacity = section == 3 ? sizeof returns
                                           : sizeof description;
            if (strcmp(trimmed, "END COMMENT") == 0) {
                in_comment = 0;
                section = 0;
            } else if (strcmp(trimmed, "DESCRIPTION") == 0) {
                section = 1;
            } else if (strcmp(trimmed, "EXAMPLE") == 0) {
                section = 2;
            } else if (strcmp(trimmed, "RETURNS") == 0) {
                section = 3;
            } else if (strcmp(trimmed, "OUTPUT") == 0) {
                section = 4;
                output_without_trailing_newline = 0;
            } else if (strcmp(trimmed,
                              "OUTPUT WITHOUT TRAILING "
                              "NEWLINE") == 0) {
                section = 4;
                output_without_trailing_newline = 1;
            } else if (strncmp(trimmed, "END ", 4) == 0) {
                section = 0;
            } else if (target != NULL) {
                /* Strip the block indent a member COMMENT
                   carries; deeper indent is content. */
                const char *body = line;
                size_t strip = comment_indent;
                while (strip > 0 &&
                       (*body == ' ' || *body == '\t')) {
                    body++;
                    strip--;
                }
                strncat(target, body,
                        capacity - strlen(target) - 2);
                strncat(target, "\n",
                        capacity - strlen(target) - 1);
            }
        } else if (strcmp(trimmed, "COMMENT") == 0) {
            in_comment = 1;
            section = 0;
            comment_indent = (size_t)(trimmed - line);
            output_without_trailing_newline = 0;
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        } else if (strncmp(trimmed, "//", 2) == 0) {
            const char *body = trimmed + 2;
            while (*body == ' ') {
                body++;
            }
            strncat(comment, body,
                    sizeof comment - strlen(comment) - 2);
            strncat(comment, "\n",
                    sizeof comment - strlen(comment) - 1);
        } else if (!indented &&
                   (strncmp(line, "PUBLIC ", 7) == 0 ||
                    strncmp(line, "EXPORT ", 7) == 0 ||
                    strncmp(line, "FUNCTION ", 9) == 0 ||
                    strncmp(line, "STRUCTURE ", 10) == 0 ||
                    strncmp(line, "ENUMERATION ", 12) == 0 ||
                    strncmp(line, "TRAIT ", 6) == 0 ||
                    strncmp(line, "TEMPLATE ", 9) == 0 ||
                    strncmp(line, "MACRO ", 6) == 0)) {
            doc_emit(out, 2, line, description, comment,
                     example, output,
                     output_without_trailing_newline, returns);
            comment[0] = '\0';
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
            in_enum = strstr(line, "ENUMERATION ") != NULL;
            container_public =
                in_enum || strstr(line, "STRUCTURE ") != NULL ||
                strstr(line, "CLASS ") != NULL ||
                strstr(line, "TRAIT ") != NULL;
        } else if (!indented &&
                   (strstr(line, "STRUCTURE ") != NULL ||
                    strstr(line, "CLASS ") != NULL ||
                    strstr(line, "ENUMERATION ") != NULL ||
                    strstr(line, "TRAIT ") != NULL ||
                    strncmp(line, "IMPLEMENT ", 10) == 0 ||
                    strncmp(line, "GENERIC IMPLEMENT ", 18) ==
                        0)) {
            /* A private container or an implement block:
               the container itself is not emitted, and its
               documented public members follow the same
               visibility rule as a public container. */
            in_enum = strstr(line, "ENUMERATION ") != NULL;
            container_public =
                strncmp(line, "IMPLEMENT ", 10) == 0 ||
                strncmp(line, "GENERIC IMPLEMENT ", 18) == 0;
            comment[0] = '\0';
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        } else if (!indented && strncmp(line, "END ", 4) == 0) {
            in_enum = 0;
            container_public = 0;
            comment[0] = '\0';
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        } else if (strcmp(trimmed, "ANNOTATIONS") == 0) {
            in_annotations = 1;
        } else if (in_annotations) {
            if (strcmp(trimmed, "END") == 0) {
                in_annotations = 0;
            }
        } else if (indented && container_public &&
                   (description[0] != '\0' ||
                    example[0] != '\0' || output[0] != '\0' ||
                    returns[0] != '\0' || comment[0] != '\0') &&
                   (strncmp(trimmed, "PUBLIC ", 7) == 0 ||
                    strncmp(trimmed, "EXPORT ", 7) == 0 ||
                    strncmp(trimmed, "FIELD ", 6) == 0 ||
                    strncmp(trimmed, "FUNCTION ", 9) == 0 ||
                    strncmp(trimmed, "PROPERTY ", 9) == 0 ||
                    strncmp(trimmed, "CONSTRUCTOR", 11) == 0 ||
                    strncmp(trimmed, "STATIC ", 7) == 0 ||
                    strncmp(trimmed, "GENERIC ", 8) == 0 ||
                    strncmp(trimmed, "OVERLOAD ", 9) == 0 ||
                    strncmp(trimmed, "ASYNCHRONOUS ", 13) == 0 ||
                    strncmp(trimmed, "GENERATOR ", 10) == 0 ||
                    strncmp(trimmed, "MUTABLE ", 8) == 0 ||
                    strncmp(trimmed, "REFERENCE ", 10) == 0 ||
                    (in_enum &&
                     (isalpha((unsigned char)trimmed[0]) ||
                      trimmed[0] == '_') &&
                     strncmp(trimmed, "END ", 4) != 0))) {
            /* A documented public member, or a documented
               variant of a public enumeration. A private
               member falls through and its documentation
               is dropped, as a private declaration is. */
            doc_emit(out, 3, trimmed, description, comment,
                     example, output,
                     output_without_trailing_newline, returns);
            comment[0] = '\0';
            description[0] = '\0';
            example[0] = '\0';
            output[0] = '\0';
            returns[0] = '\0';
        } else if (trimmed[0] != '\0') {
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

