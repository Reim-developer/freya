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
    list->current_file = NULL;
}

void freya_diag_add(FreyaArena *arena, FreyaDiagList *list, FreyaSpan span,
                    const char *format, ...) {
    char buffer[512];
    va_list args;
    FreyaDiag diag;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    diag.span = span;
    diag.file = list->current_file;
    diag.message = freya_arena_strdup(arena, buffer);
    /* Stable error codes by class; see docs/reference/errors.md. */
    if (strstr(buffer, "unknown") != NULL ||
        strstr(buffer, "no function") != NULL ||
        strstr(buffer, "no such") != NULL) {
        diag.code = "E0001";
    } else if (strstr(buffer, "type mismatch") != NULL ||
               strstr(buffer, "expected") != NULL) {
        diag.code = "E0002";
    } else if (strstr(buffer, "argument") != NULL) {
        diag.code = "E0003";
    } else if (strstr(buffer, "capability") != NULL ||
               strstr(buffer, "sandbox") != NULL) {
        diag.code = "E0005";
    } else if (strstr(buffer, "unexpected") != NULL ||
               strstr(buffer, "expected '") != NULL) {
        diag.code = "E0004";
    } else {
        diag.code = "E0000";
    }
    FREYA_VEC_PUSH(arena, &list->items, FreyaDiag, diag);
}

int freya_diag_has_errors(const FreyaDiagList *list) {
    return list->items.count > 0;
}

void freya_diag_print(const FreyaDiagList *list, const char *file_name,
                      FILE *out) {
    size_t i;
    for (i = 0; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        fprintf(out, "%s:%zu:%zu: error[%s]: %s\n",
                diag->file != NULL ? diag->file : file_name,
                diag->span.line,
                diag->span.column,
                diag->code == NULL ? "E0000" : diag->code,
                diag->message);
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
