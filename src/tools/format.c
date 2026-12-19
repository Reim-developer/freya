#include <stdlib.h>
#include <string.h>

#include "freya/lexer.h"
#include "freya/tools.h"

/* Token-based formatter. The lexer already knows every token's
   exact source span, so formatting re-emits the original token
   text (literals, string interpolations, and number suffixes are
   byte-identical) with canonical spacing and indentation, and
   recovers comments from the gaps between tokens. Logical lines
   are preserved as written: the formatter never joins or splits a
   line, which keeps it semantics-preserving by construction and
   idempotent. Indentation follows block depth: a line whose last
   token is a block-opening colon indents the next line, a line
   starting with end, else, or elif dedents, and open brackets
   indent continuation lines. */

typedef struct {
    char *data;
    size_t count;
    size_t capacity;
    int failed;
} Buffer;

static void buffer_append(Buffer *buffer, const char *data,
                          size_t length) {
    if (buffer->failed) {
        return;
    }
    if (buffer->count + length + 1 > buffer->capacity) {
        size_t capacity =
            buffer->capacity == 0 ? 1024 : buffer->capacity;
        char *grown;
        while (capacity < buffer->count + length + 1) {
            capacity *= 2;
        }
        grown = (char *)realloc(buffer->data, capacity);
        if (grown == NULL) {
            buffer->failed = 1;
            return;
        }
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->count, data, length);
    buffer->count += length;
    buffer->data[buffer->count] = '\0';
}

static void buffer_append_char(Buffer *buffer, char c) {
    buffer_append(buffer, &c, 1);
}

static void buffer_append_tabs(Buffer *buffer, int depth) {
    int i;
    for (i = 0; i < depth; i++) {
        buffer_append_char(buffer, '\t');
    }
}

static int is_open_bracket(FreyaTokenKind kind) {
    return kind == FREYA_TOK_LPAREN || kind == FREYA_TOK_LBRACKET ||
           kind == FREYA_TOK_LBRACE;
}

static int is_close_bracket(FreyaTokenKind kind) {
    return kind == FREYA_TOK_RPAREN || kind == FREYA_TOK_RBRACKET ||
           kind == FREYA_TOK_RBRACE;
}

static int is_binary_operator(FreyaTokenKind kind) {
    switch (kind) {
    case FREYA_TOK_ASSIGN:
    case FREYA_TOK_EQ:
    case FREYA_TOK_NE:
    case FREYA_TOK_LT:
    case FREYA_TOK_LE:
    case FREYA_TOK_GT:
    case FREYA_TOK_GE:
    case FREYA_TOK_PLUS:
    case FREYA_TOK_STAR:
    case FREYA_TOK_SLASH:
    case FREYA_TOK_PERCENT:
    case FREYA_TOK_AMP:
    case FREYA_TOK_PIPE:
    case FREYA_TOK_CARET:
    case FREYA_TOK_SHL:
    case FREYA_TOK_SHR:
    case FREYA_TOK_STARSTAR:
    case FREYA_TOK_SLASHSLASH:
    case FREYA_TOK_ARROW:
    case FREYA_TOK_FAT_ARROW:
    case FREYA_TOK_PLUS_ASSIGN:
    case FREYA_TOK_MINUS_ASSIGN:
    case FREYA_TOK_STAR_ASSIGN:
    case FREYA_TOK_SLASH_ASSIGN:
    case FREYA_TOK_PERCENT_ASSIGN:
    case FREYA_TOK_AMP_ASSIGN:
    case FREYA_TOK_PIPE_ASSIGN:
    case FREYA_TOK_CARET_ASSIGN:
    case FREYA_TOK_SHL_ASSIGN:
    case FREYA_TOK_SHR_ASSIGN:
    case FREYA_TOK_POW_ASSIGN:
    case FREYA_TOK_FLOOR_DIV_ASSIGN:
    case FREYA_TOK_AND:
    case FREYA_TOK_OR:
    case FREYA_TOK_IN:
        return 1;
    default:
        return 0;
    }
}

/* Whether a space belongs between prev and cur on one line. The
   line's tokens are available for lookahead where the pair alone
   is ambiguous (generics versus comparison, unary minus). */
static int space_between(const FreyaToken *line, size_t count,
                         size_t at) {
    FreyaTokenKind prev = line[at - 1].kind;
    FreyaTokenKind cur = line[at].kind;
    size_t i;
    (void)count;
    /* Ternary ? and its colon space like binary operators; the
       optional-type ? hugs. A colon later on the line at the same
       bracket depth marks the ternary form. */
    if (cur == FREYA_TOK_QUESTION) {
        int brackets = 0;
        for (i = at + 1; i < count; i++) {
            if (is_open_bracket(line[i].kind)) {
                brackets++;
            } else if (is_close_bracket(line[i].kind)) {
                brackets--;
            } else if (line[i].kind == FREYA_TOK_COLON &&
                       brackets == 0) {
                return 1;
            }
        }
        return 0;
    }
    if (cur == FREYA_TOK_COLON) {
        int brackets = 0;
        for (i = at; i-- > 0;) {
            if (is_close_bracket(line[i].kind)) {
                brackets++;
            } else if (is_open_bracket(line[i].kind)) {
                brackets--;
            } else if (line[i].kind == FREYA_TOK_QUESTION &&
                       brackets == 0) {
                return 1;
            } else if (line[i].kind == FREYA_TOK_COLON &&
                       brackets == 0) {
                break;
            }
        }
        return 0;
    }
    if ((cur == FREYA_TOK_DOTDOT || cur == FREYA_TOK_DOTDOTEQ) &&
        (prev == FREYA_TOK_COMMA || prev == FREYA_TOK_LBRACE)) {
        return 1; /* rest pattern: { x, .. } */
    }
    /* No space before closers, separators, and postfix forms. */
    if (cur == FREYA_TOK_RBRACE) {
        return prev != FREYA_TOK_LBRACE;
    }
    if (cur == FREYA_TOK_RPAREN || cur == FREYA_TOK_RBRACKET ||
        cur == FREYA_TOK_COMMA ||
        cur == FREYA_TOK_DOT ||
        cur == FREYA_TOK_DOTDOT || cur == FREYA_TOK_DOTDOTEQ ||
        cur == FREYA_TOK_COLONCOLON ||
        cur == FREYA_TOK_ELLIPSIS || cur == FREYA_TOK_PLUSPLUS ||
        cur == FREYA_TOK_MINUSMINUS ||
        cur == FREYA_TOK_INTERP_MID || cur == FREYA_TOK_INTERP_END) {
        return 0;
    }
    /* No space after openers and prefix forms. */
    if (prev == FREYA_TOK_LPAREN || prev == FREYA_TOK_LBRACKET ||
        prev == FREYA_TOK_DOT || prev == FREYA_TOK_DOTDOT ||
        prev == FREYA_TOK_DOTDOTEQ || prev == FREYA_TOK_COLONCOLON ||
        prev == FREYA_TOK_TILDE ||
        prev == FREYA_TOK_INTERP_START ||
        prev == FREYA_TOK_INTERP_MID) {
        return 0;
    }
    if (prev == FREYA_TOK_LBRACE) {
        return cur != FREYA_TOK_RBRACE;
    }
    /* A call, index, or generic argument list hugs its callee:
       name(, name[, name<. A bracket after a keyword or operator
       is a literal or grouping and keeps its space. */
    if ((cur == FREYA_TOK_LPAREN || cur == FREYA_TOK_LBRACKET) &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_FN ||
         prev == FREYA_TOK_STRING ||
         prev == FREYA_TOK_RPAREN ||
         prev == FREYA_TOK_RBRACKET || prev == FREYA_TOK_GT ||
         prev == FREYA_TOK_SHR || prev == FREYA_TOK_QUESTION)) {
        return 0;
    }
    if (cur == FREYA_TOK_LBRACE &&
        (prev == FREYA_TOK_IDENT || prev == FREYA_TOK_GT)) {
        return 1; /* struct literal: Point { x: 1 } */
    }
    /* Generics: an identifier directly followed by < ... > where
       the closing > is followed by (, :, ,, ), ], =, or the end of
       the line is a type argument list and hugs; anything else is
       a comparison and spaces. Nested generics close with the >>
       shift token, which counts for two. */
    if (cur == FREYA_TOK_LT && prev == FREYA_TOK_IMPL) {
        return 0; /* impl<T> always opens type parameters */
    }
    if (cur == FREYA_TOK_LT && prev == FREYA_TOK_IDENT) {
        int depth = 0;
        for (i = at; i < count; i++) {
            FreyaTokenKind kind = line[i].kind;
            if (kind == FREYA_TOK_LT) {
                depth++;
            } else if (kind == FREYA_TOK_GT) {
                depth--;
            } else if (kind == FREYA_TOK_SHR) {
                depth -= 2;
                if (depth < 0) {
                    depth = 0; /* >> closes nested generics */
                }
            } else if (kind == FREYA_TOK_ASSIGN) {
                break;
            }
            if (depth == 0) {
                FreyaTokenKind after =
                    i + 1 < count ? line[i + 1].kind : FREYA_TOK_EOF;
                if (after == FREYA_TOK_LPAREN ||
                    after == FREYA_TOK_COLON ||
                    after == FREYA_TOK_COMMA ||
                    after == FREYA_TOK_RPAREN ||
                    after == FREYA_TOK_RBRACKET ||
                    after == FREYA_TOK_ASSIGN ||
                    after == FREYA_TOK_EOF ||
                    after == FREYA_TOK_DOT ||
                    after == FREYA_TOK_COLONCOLON ||
                    after == FREYA_TOK_LBRACE ||
                    after == FREYA_TOK_ARROW ||
                    after == FREYA_TOK_IN ||
                    after == FREYA_TOK_FOR ||
                    after == FREYA_TOK_LBRACKET ||
                    after == FREYA_TOK_FAT_ARROW ||
                    after == FREYA_TOK_GT ||
                    after == FREYA_TOK_SHR ||
                    after == FREYA_TOK_QUESTION) {
                    return 0;
                }
                break;
            }
            if (depth < 0) {
                break;
            }
        }
        return 1;
    }
    if (prev == FREYA_TOK_LT || cur == FREYA_TOK_GT ||
        cur == FREYA_TOK_SHR) {
        /* Inside a generic argument list the angle brackets hug;
           a comparison keeps its spaces. Whether this point is
           inside generics is recomputed from the line start with
           the same lookahead rule. */
        int generic_depth = 0;
        size_t j;
        for (j = 1; j < at; j++) {
            if (line[j].kind == FREYA_TOK_LT &&
                (line[j - 1].kind == FREYA_TOK_IDENT ||
                 line[j - 1].kind == FREYA_TOK_IMPL) &&
                !space_between(line, count, j)) {
                generic_depth++;
            } else if (line[j].kind == FREYA_TOK_GT &&
                       generic_depth > 0) {
                generic_depth--;
            } else if (line[j].kind == FREYA_TOK_SHR &&
                       generic_depth > 0) {
                generic_depth -= 2;
                if (generic_depth < 0) {
                    generic_depth = 0;
                }
            }
        }
        if (prev == FREYA_TOK_LT) {
            return generic_depth > 0 ? 0 : 1;
        }
        return generic_depth > 0 ? 0 : 1;
    }
    /* Unary minus and not: no space after, when the previous token
       cannot end an operand. */
    if (prev == FREYA_TOK_AT) {
        return at >= 2; /* value @ Pattern; a decorator hugs */
    }
    if (prev == FREYA_TOK_NOT) {
        return 1;
    }
    if (prev == FREYA_TOK_MINUS) {
        FreyaTokenKind before =
            at >= 2 ? line[at - 2].kind : FREYA_TOK_EOF;
        if (at < 2 || is_binary_operator(before) ||
            is_open_bracket(before) || before == FREYA_TOK_COMMA ||
            before == FREYA_TOK_COLON || before == FREYA_TOK_RETURN ||
            before == FREYA_TOK_ASSIGN || before == FREYA_TOK_YIELD ||
            before == FREYA_TOK_MATCH ||
            before == FREYA_TOK_QUESTION ||
            before == FREYA_TOK_NOT ||
            before == FREYA_TOK_MINUS) {
            return 0;
        }
        return 1;
    }
    if (prev == FREYA_TOK_COLON) {
        /* Inside a string interpolation, a colon introduces a
           format spec and hugs it: "{42:5}". */
        for (i = at; i-- > 0;) {
            if (line[i].kind == FREYA_TOK_INTERP_START ||
                line[i].kind == FREYA_TOK_INTERP_MID) {
                return 0;
            }
            if (line[i].kind == FREYA_TOK_INTERP_END) {
                break;
            }
        }
        return 1;
    }
    if (is_binary_operator(prev) || is_binary_operator(cur) ||
        cur == FREYA_TOK_MINUS) {
        return 1;
    }
    return 1;
}

char *freya_format_source(FreyaArena *arena, const char *source,
                          size_t length, FreyaDiagList *diags) {
    FreyaLexResult lexed = freya_lex(arena, source, length, diags);
    const FreyaToken *tokens =
        (const FreyaToken *)lexed.tokens.items;
    size_t token_count = lexed.tokens.count;
    Buffer out;
    size_t at = 0;
    size_t prev_end = 0;
    size_t prev_line = 1;
    int depth = 0;
    int bracket_depth = 0;
    int continuation = 0;
    int wrote_line = 0;
    memset(&out, 0, sizeof out);
    if (freya_diag_has_errors(diags)) {
        return NULL;
    }
    while (at < token_count) {
        size_t line_start = at;
        size_t line_end;
        size_t i;
        int line_depth;
        int opens_block = 0;
        /* Collect one logical line. */
        while (at < token_count &&
               tokens[at].kind != FREYA_TOK_NEWLINE &&
               tokens[at].kind != FREYA_TOK_EOF) {
            at++;
        }
        line_end = at;
        if (at < token_count && tokens[at].kind == FREYA_TOK_NEWLINE) {
            at++;
        }
        if (line_start == line_end) {
            if (at < token_count &&
                tokens[at].kind == FREYA_TOK_EOF) {
                break;
            }
            continue; /* blank lines collapse via the gap logic */
        }
        /* Standalone comments and blank lines in the gap before
           this line. A comment on its own line is emitted at the
           current depth; a blank line in the source becomes one
           blank line. */
        {
            size_t gap_start = prev_end;
            size_t gap_end = tokens[line_start].span.offset;
            size_t pos = gap_start;
            size_t last_gap_line = prev_line;
            while (pos < gap_end) {
                if (source[pos] == '#') {
                    size_t comment_start = pos;
                    size_t comment_end = pos;
                    int own_line = 1;
                    size_t back = comment_start;
                    while (comment_end < length &&
                           source[comment_end] != '\n' &&
                           source[comment_end] != '\r') {
                        comment_end++;
                    }
                    while (back > 0 && source[back - 1] != '\n' &&
                           source[back - 1] != '\r') {
                        if (source[back - 1] != ' ' &&
                            source[back - 1] != '\t') {
                            own_line = 0;
                            break;
                        }
                        back--;
                    }
                    if (own_line) {
                        size_t comment_line = prev_line;
                        size_t scan;
                        for (scan = gap_start; scan < comment_start;
                             scan++) {
                            if (source[scan] == '\n') {
                                comment_line++;
                            }
                        }
                        if (wrote_line &&
                            comment_line > last_gap_line + 1) {
                            buffer_append_char(&out, '\n');
                        }
                        last_gap_line = comment_line;
                        buffer_append_tabs(
                            &out, depth + (bracket_depth > 0 ? 1 : 0));
                        buffer_append(&out, source + comment_start,
                                      comment_end - comment_start);
                        buffer_append_char(&out, '\n');
                        wrote_line = 1;
                    }
                    pos = comment_end;
                } else {
                    pos++;
                }
            }
            if (wrote_line &&
                tokens[line_start].span.line > last_gap_line + 1) {
                buffer_append_char(&out, '\n');
            }
        }
        /* Indentation for this line. */
        line_depth =
            depth + (bracket_depth > 0 ? 1 : 0) + continuation;
        continuation = 0;
        if (tokens[line_start].kind == FREYA_TOK_END ||
            tokens[line_start].kind == FREYA_TOK_ELSE ||
            tokens[line_start].kind == FREYA_TOK_ELIF) {
            line_depth =
                depth - 1 + (bracket_depth > 0 ? 1 : 0);
            if (line_depth < 0) {
                line_depth = 0;
            }
        }
        if (is_close_bracket(tokens[line_start].kind) &&
            bracket_depth > 0) {
            line_depth--;
        }
        buffer_append_tabs(&out, line_depth);
        for (i = line_start; i < line_end; i++) {
            if (i > line_start &&
                space_between(tokens + line_start,
                              line_end - line_start, i - line_start)) {
                buffer_append_char(&out, ' ');
            }
            if (tokens[i].kind == FREYA_TOK_INTERP_MID ||
                tokens[i].kind == FREYA_TOK_INTERP_END) {
                /* The resume chunk's span starts after the closing
                   brace of the interpolation. */
                buffer_append_char(&out, '}');
            }
            buffer_append(&out, source + tokens[i].span.offset,
                          tokens[i].span.length);
            if (is_open_bracket(tokens[i].kind)) {
                bracket_depth++;
            } else if (is_close_bracket(tokens[i].kind) &&
                       bracket_depth > 0) {
                bracket_depth--;
            }
        }
        /* Trailing comment on the same source line. */
        {
            size_t pos = tokens[line_end - 1].span.offset +
                         tokens[line_end - 1].span.length;
            size_t line_no = tokens[line_end - 1].span.line;
            while (pos < length && source[pos] != '\n' &&
                   source[pos] != '\r') {
                if (source[pos] == '#') {
                    size_t comment_end = pos;
                    while (comment_end < length &&
                           source[comment_end] != '\n' &&
                           source[comment_end] != '\r') {
                        comment_end++;
                    }
                    buffer_append(&out, "  ", 2);
                    buffer_append(&out, source + pos,
                                  comment_end - pos);
                    pos = comment_end;
                    break;
                }
                pos++;
            }
            prev_line = line_no;
            prev_end = pos;
        }
        buffer_append_char(&out, '\n');
        wrote_line = 1;
        /* Block depth for the next line: a colon as the last token
           at bracket depth zero opens a block; end closes one.
           else/elif close and reopen. */
        if (tokens[line_end - 1].kind == FREYA_TOK_COLON &&
            bracket_depth == 0) {
            opens_block = 1;
        }
        if (tokens[line_start].kind == FREYA_TOK_END) {
            if (depth > 0) {
                depth--;
            }
        } else if (tokens[line_start].kind == FREYA_TOK_ELSE ||
                   tokens[line_start].kind == FREYA_TOK_ELIF) {
            /* depth unchanged: dedent for this line, block reopens */
        } else if (opens_block) {
            depth++;
        }
        if (tokens[line_start].kind == FREYA_TOK_END &&
            opens_block) {
            depth++; /* "end:" does not occur; keep depth sane */
        }
        if (tokens[line_end - 1].kind == FREYA_TOK_FAT_ARROW ||
            tokens[line_end - 1].kind == FREYA_TOK_AND ||
            tokens[line_end - 1].kind == FREYA_TOK_OR ||
            tokens[line_end - 1].kind == FREYA_TOK_ASSIGN ||
            tokens[line_end - 1].kind == FREYA_TOK_PLUS ||
            tokens[line_end - 1].kind == FREYA_TOK_MINUS ||
            tokens[line_end - 1].kind == FREYA_TOK_STAR ||
            tokens[line_end - 1].kind == FREYA_TOK_SLASH ||
            tokens[line_end - 1].kind == FREYA_TOK_PERCENT) {
            /* Lambda body or expression continuation. */
            continuation = 1;
        }
    }
    /* Trailing standalone comments after the last token line. */
    {
        size_t pos = prev_end;
        while (pos < length) {
            if (source[pos] == '#') {
                size_t comment_end = pos;
                while (comment_end < length &&
                       source[comment_end] != '\n' &&
                       source[comment_end] != '\r') {
                    comment_end++;
                }
                buffer_append_tabs(&out, depth);
                buffer_append(&out, source + pos,
                              comment_end - pos);
                buffer_append_char(&out, '\n');
                pos = comment_end;
            } else {
                pos++;
            }
        }
    }
    if (out.count == 0) {
        buffer_append_char(&out, '\n');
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
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(err, "freya fmt: unknown option '%s'\n", argv[i]);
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
            fprintf(err, "freya: cannot read '%s'\n", path);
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
                    fprintf(err, "freya: cannot write '%s'\n", path);
                    status = 2;
                }
            }
        }
        free(formatted);
        free(source);
        freya_arena_free(arena);
    }
    if (files == 0) {
        fputs("freya fmt: expected at least one file\n", err);
        return 2;
    }
    return status;
}
