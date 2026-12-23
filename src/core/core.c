#include "freya/core.h"

#include "core/alloc.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

/* Named escapes, indexed by byte; NULL means no named form. */
static const char *const escape_names[256] = {
    ['"'] = "\\\"",
    ['\\'] = "\\\\",
    ['\n'] = "\\n",
    ['\r'] = "\\r",
    ['\t'] = "\\t",
};

size_t freya_escape_byte(unsigned char byte, int ascii_only,
                         char out[5]) {
    static const char hex[] = "0123456789abcdef";
    const char *named = escape_names[byte];
    if (named != NULL) {
        out[0] = named[0];
        out[1] = named[1];
        return 2;
    }
    if (byte >= 0x20 && byte != 0x7F &&
        (byte < 0x80 || !ascii_only)) {
        out[0] = (char)byte;
        return 1;
    }
    out[0] = '\\';
    out[1] = 'x';
    out[2] = hex[byte >> 4];
    out[3] = hex[byte & 0xF];
    return 4;
}

struct FreyaArenaBlock {
    struct FreyaArenaBlock *next;
    size_t capacity;
    size_t used;
    unsigned char data[1]; /* capacity bytes follow the header */
};

/* One interned string. Invariant: text is an arena copy of
   length bytes plus a NUL, hash is the full hash of those
   bytes, and an empty slot has text NULL. The table is
   malloc'd (not arena) so growth frees the old table
   instead of abandoning it; entries never move because
   they point into arena blocks. */
typedef struct {
    const char *text;
    size_t length;
    uint64_t hash;
} FreyaInternEntry;

struct FreyaArena {
    struct FreyaArenaBlock *head;
    FreyaInternEntry *intern_table;
    size_t intern_capacity; /* power of two, 0 when empty */
    size_t intern_count;
    size_t intern_requests;
    size_t intern_bytes_saved;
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
    memset(arena, 0, sizeof *arena);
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
    free(arena->intern_table);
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

/* Word-at-a-time hash with a splitmix64 finalizer, the same
   shape the collection hash uses: overlapping head/tail
   loads cover short strings in two loads, and the finalizer
   avalanches the low bits the table mask consumes. Loads
   never read outside data[0..length). */
static uint64_t intern_hash(const char *data, size_t length) {
    uint64_t hash = UINT64_C(0xCBF29CE484222325) ^
                    (uint64_t)length * UINT64_C(0x9E3779B97F4A7C15);
    size_t at = 0;
    while (at + 16 <= length) {
        uint64_t first;
        uint64_t second;
        memcpy(&first, data + at, 8);
        memcpy(&second, data + at + 8, 8);
        hash ^= first + (hash << 6) + (hash >> 2);
        hash ^= second + (hash << 6) + (hash >> 2);
        at += 16;
    }
    if (length - at >= 8) {
        uint64_t head;
        uint64_t tail;
        memcpy(&head, data + at, 8);
        memcpy(&tail, data + length - 8, 8);
        hash ^= head + (hash << 6) + (hash >> 2);
        hash ^= tail;
    } else if (length - at >= 4) {
        uint32_t head;
        uint32_t tail;
        memcpy(&head, data + at, 4);
        memcpy(&tail, data + length - 4, 4);
        hash ^= ((uint64_t)head << 32) | tail;
    } else if (length > at) {
        hash ^= ((uint64_t)(unsigned char)data[at] << 16) |
                ((uint64_t)(unsigned char)data[length - 1] << 8) |
                (uint64_t)(unsigned char)data[(at + length) / 2];
    }
    hash ^= hash >> 30;
    hash *= UINT64_C(0xBF58476D1CE4E5B9);
    hash ^= hash >> 27;
    hash *= UINT64_C(0x94D049BB133111EB);
    hash ^= hash >> 31;
    return hash;
}

static void intern_grow(FreyaArena *arena) {
    size_t new_capacity =
        arena->intern_capacity == 0 ? 256 : arena->intern_capacity * 2;
    FreyaInternEntry *table = (FreyaInternEntry *)freya_xmalloc(
        new_capacity * sizeof *table);
    size_t i;
    memset(table, 0, new_capacity * sizeof *table);
    for (i = 0; i < arena->intern_capacity; i++) {
        FreyaInternEntry entry = arena->intern_table[i];
        size_t at;
        if (entry.text == NULL) {
            continue;
        }
        at = (size_t)entry.hash & (new_capacity - 1);
        while (table[at].text != NULL) {
            at = (at + 1) & (new_capacity - 1);
        }
        table[at] = entry;
    }
    free(arena->intern_table);
    arena->intern_table = table;
    arena->intern_capacity = new_capacity;
}

const char *freya_arena_intern(FreyaArena *arena, const char *data,
                               size_t length) {
    uint64_t hash;
    size_t mask;
    size_t at;
    arena->intern_requests++;
    /* Keep load under 70 percent so probe chains stay short
       even for adversarial identifier sets. */
    if ((arena->intern_count + 1) * 10 >=
        arena->intern_capacity * 7) {
        intern_grow(arena);
    }
    hash = intern_hash(data, length);
    mask = arena->intern_capacity - 1;
    at = (size_t)hash & mask;
    for (;;) {
        FreyaInternEntry *entry = &arena->intern_table[at];
        if (entry->text == NULL) {
            entry->text = freya_arena_strndup(arena, data, length);
            entry->length = length;
            entry->hash = hash;
            arena->intern_count++;
            return entry->text;
        }
        if (entry->hash == hash && entry->length == length &&
            memcmp(entry->text, data, length) == 0) {
            arena->intern_bytes_saved += length + 1;
            return entry->text;
        }
        at = (at + 1) & mask;
    }
}

FreyaInternStats freya_arena_intern_stats(const FreyaArena *arena) {
    FreyaInternStats stats;
    stats.requests = arena->intern_requests;
    stats.unique = arena->intern_count;
    stats.bytes_saved = arena->intern_bytes_saved;
    return stats;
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

/* Stable error codes by class; see docs/reference/errors.md.
   E0000-E0005 keep their original meanings; newer classes get
   their own codes so tools can match on the class. */
static int diag_has(const char *buffer, const char *needle) {
    return strstr(buffer, needle) != NULL;
}

static const char *diag_code_for(const char *buffer) {
    if (diag_has(buffer, "capture '") ||
        diag_has(buffer, "capture list") ||
        diag_has(buffer, "capture of mutable")) {
        return "E0012";
    }
    if (diag_has(buffer, "missing type annotation") ||
        diag_has(buffer, "missing return type annotation") ||
        diag_has(buffer, "cannot infer the type")) {
        return "E0008";
    }
    if (diag_has(buffer, "immutable") ||
        diag_has(buffer, "mutable var") ||
        diag_has(buffer, "'let' keyword was removed") ||
        diag_has(buffer, "spelling was removed") ||
        diag_has(buffer, "removed spelling")) {
        return "E0006";
    }
    if (diag_has(buffer, "is private") ||
        diag_has(buffer, "private fields") ||
        diag_has(buffer, "private member")) {
        return "E0007";
    }
    if (diag_has(buffer, "constructor") ||
        diag_has(buffer, "has no static method") ||
        diag_has(buffer, "is not static")) {
        return "E0009";
    }
    if (diag_has(buffer, "unknown module") ||
        diag_has(buffer, "import cycle") ||
        diag_has(buffer, "cannot import") ||
        (diag_has(buffer, "import") &&
         (diag_has(buffer, "not found") ||
          diag_has(buffer, "cycle") ||
          diag_has(buffer, "does not export")))) {
        return "E0010";
    }
    if (diag_has(buffer, "runtime error") ||
        diag_has(buffer, "division by zero") ||
        diag_has(buffer, "overflow") ||
        diag_has(buffer, "out of bounds") ||
        diag_has(buffer, "stack overflow")) {
        return "E0011";
    }
    if (diag_has(buffer, "annotation '") ||
        diag_has(buffer, "annotation '@") ||
        diag_has(buffer, "annotation block") ||
        diag_has(buffer, "annotation argument") ||
        diag_has(buffer, "annotation target") ||
        diag_has(buffer, "annotation retention") ||
        diag_has(buffer, "annotation option") ||
        diag_has(buffer, "annotation parameter") ||
        diag_has(buffer, "annotation default") ||
        diag_has(buffer, "annotations[") ||
        diag_has(buffer, "'@must_use'") ||
        diag_has(buffer, "'@inline'") ||
        diag_has(buffer, "'@deprecated") ||
        diag_has(buffer, "deprecation level")) {
        return "E0013";
    }
    if (diag_has(buffer, "unknown") ||
        diag_has(buffer, "no function") ||
        diag_has(buffer, "no such") ||
        diag_has(buffer, "has no field") ||
        diag_has(buffer, "has no variant") ||
        diag_has(buffer, "has no method") ||
        diag_has(buffer, "not declared") ||
        diag_has(buffer, "undefined")) {
        return "E0001";
    }
    /* Parser expectations open with "expected " and are syntax
       errors; checker type errors carry a context prefix or
       the words "type mismatch", so they never match here. */
    if (strncmp(buffer, "expected ", 9) == 0 ||
        diag_has(buffer, "cannot declare type parameters") ||
        diag_has(buffer, "takes no names")) {
        return "E0004";
    }
    if (diag_has(buffer, "type mismatch") ||
        diag_has(buffer, "must be") ||
        (diag_has(buffer, "requires") &&
         diag_has(buffer, "found"))) {
        return "E0002";
    }
    if (diag_has(buffer, "argument")) {
        return "E0003";
    }
    if (diag_has(buffer, "capability") ||
        diag_has(buffer, "sandbox")) {
        return "E0005";
    }
    if (diag_has(buffer, "unexpected") ||
        diag_has(buffer, "unterminated") ||
        diag_has(buffer, "invalid") ||
        diag_has(buffer, "escape") ||
        diag_has(buffer, "literal") ||
        diag_has(buffer, "expected")) {
        return "E0004";
    }
    return "E0000";
}

/* Default caret label by diagnostic class, used when the call
   site did not supply one, so every diagnostic renders with a
   label under its caret span like rustc. */
static const char *diag_label_for(const char *buffer,
                                  const char *code) {
    if (diag_has(buffer, "missing type annotation") ||
        diag_has(buffer, "missing return type annotation")) {
        return "missing type annotation";
    }
    if (diag_has(buffer, "immutable")) {
        return "immutable binding";
    }
    if (diag_has(buffer, "'let' keyword was removed")) {
        return "'let' is not a binding keyword";
    }
    if (diag_has(buffer, "constructor spelling was removed")) {
        return "removed constructor spelling";
    }
    if (diag_has(buffer, "is private") ||
        diag_has(buffer, "private fields")) {
        return "private member";
    }
    if (strcmp(code, "E0001") == 0) {
        return "not found in this scope";
    }
    if (strcmp(code, "E0002") == 0) {
        return "type mismatch";
    }
    if (strcmp(code, "E0003") == 0) {
        return "argument mismatch";
    }
    if (strcmp(code, "E0004") == 0) {
        return "syntax error";
    }
    if (strcmp(code, "E0005") == 0) {
        return "not permitted here";
    }
    if (strcmp(code, "E0009") == 0) {
        return "constructor error";
    }
    if (strcmp(code, "E0010") == 0) {
        return "module error";
    }
    if (strcmp(code, "E0011") == 0) {
        return "runtime error";
    }
    if (strcmp(code, "E0012") == 0) {
        return "capture error";
    }
    if (strcmp(code, "E0013") == 0) {
        return "annotation error";
    }
    return "error";
}

/* Default help by diagnostic class, used when the call site
   supplied none and the message carries no suggestion of its
   own. Specific call sites override this with a concrete fix. */
static const char *diag_help_for(const char *buffer,
                                 const char *code) {
    if (diag_has(buffer, "; did you mean ")) {
        return NULL; /* extracted from the message below */
    }
    if (diag_has(buffer, "immutable")) {
        return "declare the binding with 'mutable var' to allow "
               "mutation";
    }
    if (strcmp(code, "E0008") == 0) {
        return "add an explicit ': type' annotation; annotations "
               "are required outside concise mode";
    }
    if (strcmp(code, "E0001") == 0) {
        return "check the spelling, or declare or import the "
               "name before using it";
    }
    if (strcmp(code, "E0002") == 0) {
        return "change the value to the expected type, or change "
               "the annotation to match the value";
    }
    if (strcmp(code, "E0003") == 0) {
        return "match the declared parameter list: count, order, "
               "and names";
    }
    if (strcmp(code, "E0004") == 0) {
        return "compare with the grammar in the language "
               "reference";
    }
    if (strcmp(code, "E0005") == 0) {
        return "grant the capability in build.frey or remove "
               "the restricted operation";
    }
    if (strcmp(code, "E0007") == 0) {
        return "declare the member 'pub' or access it from "
               "inside the class body";
    }
    if (strcmp(code, "E0009") == 0) {
        return "construct values with 'new Type(...)'";
    }
    if (strcmp(code, "E0010") == 0) {
        return "check the import path and the module tree in "
               "build.frey";
    }
    if (strcmp(code, "E0012") == 0) {
        return "name every captured binding in the "
               "'[capture ...]' list, or write '[auto capture]'";
    }
    return NULL;
}

static void diag_add_v(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, const char *code,
                       const char *label,
                       const char *help, const char *format,
                       va_list args) {
    /* Exact-size formatting: a diagnostic naming every
       searched std root under a long install path outgrows
       any fixed buffer, and truncating it would drop the
       tail that tells the user what to fix. */
    va_list measure;
    int needed;
    char *buffer;
    FreyaDiag diag;
    va_copy(measure, args);
    needed = vsnprintf(NULL, 0, format, measure);
    va_end(measure);
    if (needed < 0) {
        needed = 0;
    }
    buffer = (char *)freya_arena_alloc(arena, (size_t)needed + 1);
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    memset(&diag, 0, sizeof diag);
    diag.span = span;
    diag.file = list->current_file;
    diag.message = buffer;
    diag.code = code != NULL ? code
                : label != NULL &&
                        strcmp(label, "runtime error") == 0
                        ? "E0011"
                        : diag_code_for(buffer);
    diag.is_warning = diag.code[0] == 'W';
    diag.label = freya_arena_strdup(
        arena, label != NULL ? label
                             : diag_label_for(buffer, diag.code));
    if (help != NULL) {
        diag.help = freya_arena_strdup(arena, help);
    } else if (diag_help_for(buffer, diag.code) != NULL) {
        diag.help =
            freya_arena_strdup(arena, diag_help_for(buffer, diag.code));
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
    diag_add_v(arena, list, span, NULL, NULL, NULL, format, args);
    va_end(args);
}

void freya_diag_add_ex(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, const char *label,
                       const char *help, const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, NULL, label, help, format, args);
    va_end(args);
}

void freya_diag_add_coded(FreyaArena *arena, FreyaDiagList *list,
                          FreyaSpan span, const char *code,
                          const char *label, const char *help,
                          const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, code, label, help, format, args);
    va_end(args);
}

int freya_diag_has_errors(const FreyaDiagList *list) {
    size_t i;
    for (i = 0; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        if (!diag->is_warning) {
            return 1;
        }
    }
    return 0;
}

int freya_diag_has_warnings(const FreyaDiagList *list) {
    size_t i;
    for (i = 0; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        if (diag->is_warning) {
            return 1;
        }
    }
    return 0;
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
    freya_diag_print_from(list, file_name, out, 0);
}

void freya_diag_print_from(const FreyaDiagList *list,
                           const char *file_name, FILE *out,
                           size_t from) {
    size_t i;
    for (i = from; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        const char *file =
            diag->file != NULL ? diag->file : file_name;
        const FreyaDiagSource *source =
            diag_source_for(list, diag->file);
        size_t gutter = 1;
        size_t line_no = diag->span.line;
        fprintf(out, "%s:%zu:%zu: %s[%s]: %s\n", file,
                diag->span.line, diag->span.column,
                diag->is_warning ? "warning" : "error",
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
