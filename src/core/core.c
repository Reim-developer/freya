#include "freya/core.h"

#include "core/alloc.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

struct FreyaArenaBlock {
    struct FreyaArenaBlock *next;
    size_t capacity;
    size_t used;
    unsigned char data[1]; /* capacity bytes follow the header */
};

struct FreyaArena {
    struct FreyaArenaBlock *head;
};

#define FREYA_ARENA_BLOCK_SIZE 65536

void freya_oom(void) {
    fputs("freya: out of memory\n", stderr);
    exit(2);
}

void *freya_xmalloc(size_t size) {
    void *ptr = malloc(size == 0 ? 1 : size);
    if (ptr == NULL) {
        freya_oom();
    }
    return ptr;
}

void *freya_xrealloc(void *ptr, size_t size) {
    void *grown = realloc(ptr, size == 0 ? 1 : size);
    if (grown == NULL) {
        freya_oom();
    }
    return grown;
}

FreyaArena *freya_arena_new(void) {
    FreyaArena *arena = (FreyaArena *)freya_xmalloc(sizeof *arena);
    arena->head = NULL;
    return arena;
}

void freya_arena_free(FreyaArena *arena) {
    struct FreyaArenaBlock *block;
    if (arena == NULL) {
        return;
    }
    block = arena->head;
    while (block != NULL) {
        struct FreyaArenaBlock *next = block->next;
        free(block);
        block = next;
    }
    free(arena);
}

/* MSVC in C11 mode does not provide max_align_t; a union of the
   widest fundamental types has the same alignment purpose. */
typedef union {
    long double long_double_value;
    void *pointer_value;
    long long long_long_value;
    double double_value;
} FreyaMaxAlign;

void *freya_arena_alloc(FreyaArena *arena, size_t size) {
    const size_t alignment = _Alignof(FreyaMaxAlign);
    size_t aligned;
    struct FreyaArenaBlock *block = arena->head;
    void *result;
    if (size > SIZE_MAX - (alignment - 1) - sizeof *block) {
        freya_oom();
    }
    aligned = (size + alignment - 1) & ~(alignment - 1);
    if (aligned == 0) {
        aligned = alignment;
    }
    if (block == NULL || aligned > block->capacity - block->used) {
        size_t capacity = aligned > FREYA_ARENA_BLOCK_SIZE
                              ? aligned
                              : FREYA_ARENA_BLOCK_SIZE;
        block = (struct FreyaArenaBlock *)freya_xmalloc(
            sizeof *block + capacity);
        block->next = arena->head;
        block->capacity = capacity;
        block->used = 0;
        arena->head = block;
    }
    result = block->data + block->used;
    block->used += aligned;
    memset(result, 0, size);
    return result;
}

char *freya_arena_strndup(FreyaArena *arena, const char *data, size_t length) {
    char *copy;
    if (length == SIZE_MAX) {
        freya_oom();
    }
    copy = (char *)freya_arena_alloc(arena, length + 1);
    memcpy(copy, data, length);
    copy[length] = '\0';
    return copy;
}

char *freya_arena_strdup(FreyaArena *arena, const char *text) {
    return freya_arena_strndup(arena, text, strlen(text));
}

void freya_vec_init(FreyaVec *vec, size_t elem_size) {
    vec->items = NULL;
    vec->count = 0;
    vec->capacity = 0;
    vec->elem_size = elem_size;
}

/* Grows the vector to hold at least needed elements. Capacity
   doubling and the byte-size multiplication are overflow-checked;
   an impossible size is out of memory, like allocation failure. */
static void freya_vec_reserve(FreyaArena *arena, FreyaVec *vec,
                              size_t needed) {
    size_t new_capacity;
    void *new_items;
    if (needed <= vec->capacity) {
        return;
    }
    new_capacity = vec->capacity == 0 ? 8 : vec->capacity;
    while (new_capacity < needed) {
        if (new_capacity > SIZE_MAX / 2) {
            new_capacity = needed;
            break;
        }
        new_capacity *= 2;
    }
    if (vec->elem_size != 0 &&
        new_capacity > SIZE_MAX / vec->elem_size) {
        freya_oom();
    }
    new_items =
        freya_arena_alloc(arena, new_capacity * vec->elem_size);
    if (vec->items != NULL) {
        memcpy(new_items, vec->items, vec->count * vec->elem_size);
    }
    vec->items = new_items;
    vec->capacity = new_capacity;
}

void *freya_vec_push(FreyaArena *arena, FreyaVec *vec) {
    void *slot;
    if (vec->count == SIZE_MAX) {
        freya_oom();
    }
    freya_vec_reserve(arena, vec, vec->count + 1);
    slot = (unsigned char *)vec->items + vec->count * vec->elem_size;
    vec->count++;
    memset(slot, 0, vec->elem_size);
    return slot;
}

void freya_vec_append(FreyaArena *arena, FreyaVec *vec,
                      const void *items, size_t count) {
    if (count > SIZE_MAX - vec->count) {
        freya_oom();
    }
    freya_vec_reserve(arena, vec, vec->count + count);
    if (count > 0) {
        memcpy((unsigned char *)vec->items +
                   vec->count * vec->elem_size,
               items, count * vec->elem_size);
    }
    vec->count += count;
}

void *freya_vec_get(const FreyaVec *vec, size_t index) {
    return (unsigned char *)vec->items + index * vec->elem_size;
}

void freya_diag_init(FreyaDiagList *list) {
    freya_vec_init(&list->items, sizeof(FreyaDiag));
    freya_vec_init(&list->sources, sizeof(FreyaDiagSource));
    list->current_file = NULL;
}

void freya_diag_add_source(FreyaArena *arena, FreyaDiagList *list,
                           const char *file, const char *source,
                           size_t length) {
    size_t i;
    for (i = 0; i < list->sources.count; i++) {
        FreyaDiagSource *entry =
            (FreyaDiagSource *)freya_vec_get(&list->sources, i);
        int same = (entry->file == NULL && file == NULL) ||
                   (entry->file != NULL && file != NULL &&
                    strcmp(entry->file, file) == 0);
        if (same) {
            if (entry->length == length &&
                memcmp(entry->text, source, length) == 0) {
                return; /* identical re-lex: keep the copy */
            }
            entry->text = freya_arena_strndup(arena, source, length);
            entry->length = length;
            return;
        }
    }
    {
        FreyaDiagSource entry;
        entry.file = file;
        entry.text = freya_arena_strndup(arena, source, length);
        entry.length = length;
        FREYA_VEC_PUSH(arena, &list->sources, FreyaDiagSource, entry);
    }
}

/* Stable error codes by class; see docs/reference/errors.md. */
static const char *diag_code_for(const char *buffer) {
    if (strstr(buffer, "unknown") != NULL ||
        strstr(buffer, "no function") != NULL ||
        strstr(buffer, "no such") != NULL ||
        strstr(buffer, "has no field") != NULL ||
        strstr(buffer, "has no variant") != NULL ||
        strstr(buffer, "has no method") != NULL) {
        return "E0001";
    }
    if (strstr(buffer, "type mismatch") != NULL ||
        strstr(buffer, "expected") != NULL) {
        return "E0002";
    }
    if (strstr(buffer, "argument") != NULL) {
        return "E0003";
    }
    if (strstr(buffer, "capability") != NULL ||
        strstr(buffer, "sandbox") != NULL) {
        return "E0005";
    }
    if (strstr(buffer, "unexpected") != NULL) {
        return "E0004";
    }
    return "E0000";
}

static void diag_add_v(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, const char *label,
                       const char *help, const char *format,
                       va_list args) {
    char buffer[512];
    FreyaDiag diag;
    vsnprintf(buffer, sizeof buffer, format, args);
    memset(&diag, 0, sizeof diag);
    diag.span = span;
    diag.file = list->current_file;
    diag.message = freya_arena_strdup(arena, buffer);
    diag.code = diag_code_for(buffer);
    diag.label = label != NULL ? freya_arena_strdup(arena, label)
                               : NULL;
    if (help != NULL) {
        diag.help = freya_arena_strdup(arena, help);
    } else {
        /* A "; did you mean 'x'?" tail becomes the help line,
           so the suggestion renders in Rust position even
           from call sites that only format a message. */
        const char *tail = strstr(buffer, "; did you mean ");
        if (tail != NULL) {
            diag.help = freya_arena_strdup(arena, tail + 2);
        }
    }
    FREYA_VEC_PUSH(arena, &list->items, FreyaDiag, diag);
}

void freya_diag_add(FreyaArena *arena, FreyaDiagList *list, FreyaSpan span,
                    const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, NULL, NULL, format, args);
    va_end(args);
}

void freya_diag_add_ex(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, const char *label,
                       const char *help, const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, label, help, format, args);
    va_end(args);
}

int freya_diag_has_errors(const FreyaDiagList *list) {
    return list->items.count > 0;
}

/* The registered source for file, or NULL. A diagnostic with
   no file of its own falls back to the anonymous source and
   then to the single registered source, which is the shape
   of a bare lex/parse/check call in tests and embedders. */
static const FreyaDiagSource *diag_source_for(
    const FreyaDiagList *list, const char *file) {
    size_t i;
    for (i = 0; i < list->sources.count; i++) {
        const FreyaDiagSource *entry =
            (const FreyaDiagSource *)freya_vec_get(&list->sources, i);
        if ((entry->file == NULL && file == NULL) ||
            (entry->file != NULL && file != NULL &&
             strcmp(entry->file, file) == 0)) {
            return entry;
        }
    }
    if (file == NULL && list->sources.count == 1) {
        return (const FreyaDiagSource *)freya_vec_get(&list->sources,
                                                      0);
    }
    return NULL;
}

/* Visual width of the byte range [start, end) of one source
   line: tabs advance to the next multiple-of-four column and
   every UTF-8 codepoint counts one column. Wide codepoints
   therefore undercount, which only shifts the caret on lines
   mixing them before the span; the span itself is exact in
   bytes and the header column stays the byte column. */
static size_t diag_visual_width(const char *line, size_t start,
                                size_t end) {
    size_t width = 0;
    size_t i = start;
    while (i < end) {
        unsigned char c = (unsigned char)line[i];
        if (c == '\t') {
            width += 4 - (width % 4);
            i++;
        } else if ((c & 0xC0) == 0x80) {
            i++; /* continuation byte: same codepoint */
        } else {
            width++;
            i++;
        }
    }
    return width;
}

/* Prints one source line with tabs expanded the same way
   diag_visual_width measures them, so carets align. Control
   bytes other than tab render as '?' rather than reaching
   the terminal raw. */
static void diag_print_line(FILE *out, const char *line, size_t start,
                            size_t end) {
    size_t width = 0;
    size_t i;
    for (i = start; i < end; i++) {
        unsigned char c = (unsigned char)line[i];
        if (c == '\t') {
            size_t spaces = 4 - (width % 4);
            size_t j;
            for (j = 0; j < spaces; j++) {
                fputc(' ', out);
            }
            width += spaces;
        } else if (c < 0x20 || c == 0x7F) {
            fputc('?', out);
            width++;
        } else {
            fputc(c, out);
            if ((c & 0xC0) != 0x80) {
                width++;
            }
        }
    }
}

void freya_diag_print(const FreyaDiagList *list, const char *file_name,
                      FILE *out) {
    size_t i;
    for (i = 0; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        const char *file =
            diag->file != NULL ? diag->file : file_name;
        const FreyaDiagSource *source =
            diag_source_for(list, diag->file);
        size_t gutter = 1;
        size_t line_no = diag->span.line;
        fprintf(out, "%s:%zu:%zu: error[%s]: %s\n", file,
                diag->span.line, diag->span.column,
                diag->code == NULL ? "E0000" : diag->code,
                diag->message);
        while (line_no >= 10) {
            gutter++;
            line_no /= 10;
        }
        if (source != NULL && diag->span.line >= 1) {
            /* Locate the span's line by counting line breaks
               (LF, CRLF, or CR, matching the lexer). The span
               offset is authoritative when it lands on the
               recorded line; the column is the fallback for
               spans a macro expansion relocated. */
            size_t at = 0;
            size_t current = 1;
            size_t line_start = 0;
            size_t line_end;
            size_t span_start;
            size_t span_end;
            size_t window_start;
            size_t window_end;
            size_t caret_col;
            size_t caret_count;
            size_t j;
            while (current < diag->span.line && at < source->length) {
                char c = source->text[at];
                if (c == '\r' || c == '\n') {
                    if (c == '\r' && at + 1 < source->length &&
                        source->text[at + 1] == '\n') {
                        at++;
                    }
                    at++;
                    current++;
                    line_start = at;
                } else {
                    at++;
                }
            }
            if (current == diag->span.line) {
                line_end = line_start;
                while (line_end < source->length &&
                       source->text[line_end] != '\r' &&
                       source->text[line_end] != '\n') {
                    line_end++;
                }
                if (diag->span.offset >= line_start &&
                    diag->span.offset <= line_end) {
                    span_start = diag->span.offset;
                } else if (diag->span.column >= 1 &&
                           line_start + diag->span.column - 1 <=
                               line_end) {
                    span_start =
                        line_start + diag->span.column - 1;
                } else {
                    span_start = line_end;
                }
                span_end = span_start + diag->span.length;
                if (span_end > line_end || span_end < span_start) {
                    span_end = line_end;
                }
                /* A hostile or generated line is windowed
                   around the span instead of dumped whole. */
                window_start = line_start;
                window_end = line_end;
                if (line_end - line_start > 160) {
                    window_start = span_start > line_start + 60
                                       ? span_start - 60
                                       : line_start;
                    window_end = window_start + 160;
                    if (window_end > line_end) {
                        window_start = line_start;
                window_end = line_end;
                    }
                }
                fprintf(out, "%*s |\n", (int)gutter, "");
                fprintf(out, "%zu | ", diag->span.line);
                if (window_start > line_start) {
                    fputs("...", out);
                }
                diag_print_line(out, source->text, window_start,
                                window_end);
                if (window_end < line_end) {
                    fputs("...", out);
                }
                fputc('\n', out);
                caret_col =
                    (window_start > line_start ? 3 : 0) +
                    diag_visual_width(source->text, window_start,
                                      span_start);
                caret_count = diag_visual_width(
                    source->text, span_start, span_end);
                if (caret_count == 0) {
                    caret_count = 1;
                }
                fprintf(out, "%*s | ", (int)gutter, "");
                for (j = 0; j < caret_col; j++) {
                    fputc(' ', out);
                }
                for (j = 0; j < caret_count; j++) {
                    fputc('^', out);
                }
                if (diag->label != NULL) {
                    fprintf(out, " %s", diag->label);
                }
                fputc('\n', out);
            }
        }
        if (diag->help != NULL) {
            fprintf(out, "%*s = help: %s\n", (int)gutter, "",
                    diag->help);
        }
    }
}

int freya_source_is_clean(const char *source, size_t length,
                          size_t *bad_offset) {
    size_t i = 0;
    while (i < length) {
        unsigned char c = (unsigned char)source[i];
        size_t extra;
        uint32_t codepoint;
        size_t j;
        if (c == 0) {
            *bad_offset = i;
            return 0;
        }
        if (c < 0x80) {
            i++;
            continue;
        }
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            codepoint = c & 0x1F;
            if (codepoint < 2) { /* overlong */
                *bad_offset = i;
                return 0;
            }
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            codepoint = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            codepoint = c & 0x07;
        } else {
            *bad_offset = i;
            return 0;
        }
        if (i + extra >= length) {
            *bad_offset = i;
            return 0;
        }
        for (j = 1; j <= extra; j++) {
            unsigned char next = (unsigned char)source[i + j];
            if ((next & 0xC0) != 0x80) {
                *bad_offset = i;
                return 0;
            }
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        if ((extra == 2 && codepoint < 0x800) ||
            (extra == 3 && codepoint < 0x10000) || codepoint > 0x10FFFF ||
            (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
            *bad_offset = i;
            return 0;
        }
        i += extra + 1;
    }
    return 1;
}
