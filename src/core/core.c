#include "freya/core.h"

#include "core/alloc.h"
#include "core/util.h"
#include "core/utf8.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* MSVC sys/stat.h has no S_ISDIR; its _S_IFMT/_S_IFDIR
   pair is the same test. */
#if !defined(S_ISDIR) && defined(_S_IFMT)
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif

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
    out[2] = freya_hex_digit(byte >> 4);
    out[3] = freya_hex_digit(byte);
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

void freya_oom_report(void) {
    fprintf(stderr, "freya: error[%s]: out of memory\n",
            freya_diag_code_name(FREYA_DIAG_RUNTIME_RESOURCE));
}

void freya_oom(void) {
    freya_oom_report();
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
    list->suppressed_errors = 0;
    list->suppressed_warnings = 0;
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

/* The diagnostic code table. Call sites name a code; this
   table alone decides the printed code, the default caret
   label, and the default help line. Nothing here reads the
   message text: classification lives at the call site, where
   the error is known. docs/reference/errors.md mirrors this
   table as the user-facing index. */
typedef struct {
    FreyaDiagCode code;
    const char *name;
    const char *title;
    const char *label;
    const char *help;
} FreyaDiagCodeInfo;

static const FreyaDiagCodeInfo DIAG_CODES[] = {
    {FREYA_DIAG_INTERNAL, "E0000", "internal error",
     "internal error",
     "report this as a Freya bug with the smallest program that triggers it"},
    {FREYA_DIAG_LEX_INVALID_CHARACTER, "E0101", "invalid character",
     "invalid character",
     "remove the character, or write it inside a string or comment"},
    {FREYA_DIAG_LEX_UNTERMINATED, "E0102", "unterminated literal or comment",
     "unterminated construct",
     "close the construct before the end of the file"},
    {FREYA_DIAG_LEX_INVALID_ESCAPE, "E0103", "invalid escape sequence",
     "invalid escape",
     "use a documented escape such as \\n, \\t, \\\", or \\u{...}"},
    {FREYA_DIAG_LEX_INVALID_LITERAL, "E0104", "invalid literal",
     "invalid literal",
     "compare the literal with the lexical reference"},
    {FREYA_DIAG_LEX_SOURCE_ENCODING, "E0105", "invalid source encoding",
     "invalid source text",
     "save the file as UTF-8 without NUL bytes"},
    {FREYA_DIAG_LEX_LITERAL_RANGE, "E0106", "literal out of range",
     "literal out of range",
     "use a value inside the literal type's range, or a wider type"},
    {FREYA_DIAG_PARSE_EXPECTED, "E0201", "expected a token or construct",
     "expected a different token",
     "compare with the grammar in the language reference"},
    {FREYA_DIAG_PARSE_UNEXPECTED, "E0202", "unexpected token",
     "unexpected token",
     "compare with the grammar in the language reference"},
    {FREYA_DIAG_PARSE_REMOVED_SPELLING, "E0203", "removed spelling",
     "removed spelling",
     "use the current spelling named in the message"},
    {FREYA_DIAG_PARSE_TOO_DEEP, "E0204", "nesting too deep",
     "nested too deeply",
     "split the expression or type into named parts"},
    {FREYA_DIAG_PARSE_INVALID_DECLARATION, "E0205", "invalid declaration",
     "invalid declaration",
     "compare with the declaration grammar in the language reference"},
    {FREYA_DIAG_PARSE_TOO_MANY_ERRORS, "E0206", "too many diagnostics",
     "further diagnostics are suppressed",
     "fix the first reported errors, then run again"},
    {FREYA_DIAG_PARSE_MODULE_ACCESS, "E0207", "module access spelling",
     "module access uses '::'",
     "write module access with '::' through an imported alias"},
    {FREYA_DIAG_PARSE_FORMAT_SPEC, "E0208", "invalid format specification",
     "invalid format specification",
     "write the format spec as :width, :width.precision, or :.precision"},
    {FREYA_DIAG_PARSE_VISIBILITY, "E0209", "explicit visibility required",
     "visibility is explicit",
     "declare the declaration 'PRIVATE', 'PUBLIC', or 'EXPORT'"},
    {FREYA_DIAG_NAME_UNKNOWN_VARIABLE, "E0301", "unknown variable",
     "not found in this scope",
     "check the spelling, or declare the binding before using it"},
    {FREYA_DIAG_NAME_UNKNOWN_FUNCTION, "E0302", "unknown function",
     "not found in this scope",
     "check the spelling, or declare or import the function before calling it"},
    {FREYA_DIAG_NAME_UNKNOWN_TYPE, "E0303", "unknown type",
     "unknown type",
     "check the spelling, or declare or import the type before using it"},
    {FREYA_DIAG_NAME_UNKNOWN_MEMBER, "E0304", "unknown member",
     "no such member",
     "check the spelling against the members the type declares"},
    {FREYA_DIAG_NAME_DUPLICATE, "E0305", "duplicate declaration",
     "declared more than once",
     "rename or remove one of the declarations"},
    {FREYA_DIAG_NAME_SHADOW, "E0306", "shadow declaration",
     "shadowing must be declared",
     "declare a shadowing binding with 'SHADOW', and write "
     "'SHADOW' only on a binding that shadows a visible name"},
    {FREYA_DIAG_TYPE_MISMATCH, "E0401", "type mismatch",
     "type mismatch",
     "change the value to the expected type"},
    {FREYA_DIAG_TYPE_INVALID, "E0402", "invalid type",
     "invalid type",
     "use a type that is valid in this position"},
    {FREYA_DIAG_TYPE_ARGUMENT_COUNT, "E0403", "wrong number of type arguments",
     "wrong number of type arguments",
     "match the type arguments the declaration declares"},
    {FREYA_DIAG_TYPE_BOUND, "E0404", "trait bound not satisfied",
     "bound not satisfied",
     "use a type that satisfies the bound, or add the missing implement"},
    {FREYA_DIAG_TYPE_OPERATOR, "E0405", "operator not defined for these operands",
     "invalid operands",
     "use operands the operator is defined for; Freya never converts implicitly"},
    {FREYA_DIAG_TYPE_RECURSIVE, "E0406", "recursive type",
     "recursive type",
     "break the cycle with an indirection such as an array, map, or enumeration payload"},
    {FREYA_DIAG_TYPE_CANNOT_INFER, "E0407", "cannot infer a type",
     "cannot infer the type",
     "add an explicit ': TYPE' annotation"},
    {FREYA_DIAG_TYPE_MISSING_ANNOTATION, "E0408", "missing type annotation",
     "missing type annotation",
     "add an explicit ': TYPE' annotation"},
    {FREYA_DIAG_TYPE_MISSING_RETURN, "E0409", "missing return",
     "may finish without returning",
     "return a value on every path, or declare the return type void"},
    {FREYA_DIAG_TYPE_REQUIREMENT, "E0410", "type requirement not met",
     "type does not meet the requirement",
     "use a type that meets the requirement named in the message"},
    {FREYA_DIAG_TYPE_MUST_USE, "E0411", "unused Result value",
     "Result value is not used",
     "handle it with 'OTHERWISE ERROR', match, or value_or, or "
     "return or pass it on"},
    {FREYA_DIAG_ARG_COUNT, "E0501", "wrong number of arguments",
     "argument count mismatch",
     "match the declared parameter list: count and order"},
    {FREYA_DIAG_ARG_NAMED, "E0502", "invalid named argument",
     "invalid named argument",
     "match the declared parameter names, and put named arguments last"},
    {FREYA_DIAG_ARG_NOT_CALLABLE, "E0503", "value is not callable",
     "not callable",
     "call a function, method, or closure value"},
    {FREYA_DIAG_MUTABILITY_IMMUTABLE, "E0601", "assignment to an immutable binding",
     "immutable binding",
     "declare the binding with 'MUTABLE VARIABLE' to allow mutation"},
    {FREYA_DIAG_MUTABILITY_RECEIVER, "E0602", "mutating method on an immutable receiver",
     "receiver is not mutable",
     "call the method on a 'MUTABLE VARIABLE' binding"},
    {FREYA_DIAG_PRIVACY_PRIVATE, "E0701", "private member access",
     "private member",
     "declare the member 'PUBLIC' or access it from inside the declaring module or class body"},
    {FREYA_DIAG_CONSTRUCTOR_INVALID, "E0801", "invalid constructor use",
     "constructor error",
     "construct values with 'NEW Type(...)'"},
    {FREYA_DIAG_CONSTRUCTOR_FIELDS, "E0802", "invalid constructor fields",
     "invalid fields",
     "match the fields the type declares: each field once, none missing"},
    {FREYA_DIAG_MODULE_NOT_FOUND, "E0901", "module not found",
     "module not found",
     "check the import path and the module tree in build.frey"},
    {FREYA_DIAG_MODULE_CYCLE, "E0902", "import cycle",
     "import cycle",
     "break the cycle by moving the shared declarations to a third module"},
    {FREYA_DIAG_MODULE_NO_EXPORT, "E0903", "module has no such declaration",
     "no such declaration in this module",
     "check the spelling against the module's public declarations"},
    {FREYA_DIAG_MODULE_INVALID_IMPORT, "E0904", "invalid import",
     "invalid import",
     "an import names a crate and a module in its declared tree"},
    {FREYA_DIAG_MODULE_AMBIGUOUS, "E0905", "ambiguous or duplicate import",
     "ambiguous import",
     "qualify the import so it names exactly one module"},
    {FREYA_DIAG_MODULE_DUPLICATE, "E0906",
     "duplicate declaration in one module",
     "duplicate declaration",
     "define the name once across the files of the module"},
    {FREYA_DIAG_RUNTIME_ARITHMETIC, "E1001", "arithmetic error",
     "arithmetic error",
     "check the operands before the operation, or use a wrapping or checked operation"},
    {FREYA_DIAG_RUNTIME_BOUNDS, "E1002", "index or slice out of bounds",
     "out of bounds",
     "check the index against the length before accessing"},
    {FREYA_DIAG_RUNTIME_ASSERTION, "E1003", "assertion or expect failure",
     "assertion failed",
     "the asserted condition was false at this point"},
    {FREYA_DIAG_RUNTIME_RECURSION, "E1004", "call depth exceeded",
     "recursion limit exceeded",
     "reduce the recursion depth or rewrite the recursion as a loop"},
    {FREYA_DIAG_RUNTIME_CONVERSION, "E1005", "conversion out of range",
     "conversion out of range",
     "check the value against the target type's range before converting"},
    {FREYA_DIAG_RUNTIME_NATIVE, "E1006", "native or FFI failure",
     "native or FFI failure",
     "check the value against the foreign or native function signature"},
    {FREYA_DIAG_RUNTIME_FAILURE, "E1007", "runtime failure",
     "runtime error",
     "the operation could not be completed at runtime"},
    {FREYA_DIAG_RUNTIME_RESOURCE, "E1008", "resource limit exceeded",
     "resource limit exceeded",
     "reduce the input size or raise the configured limit"},
    {FREYA_DIAG_RUNTIME_CONCURRENCY, "E1009", "concurrency failure",
     "concurrency error",
     "check the channel, task, or thread state before the operation"},
    {FREYA_DIAG_RUNTIME_INVALID, "E1010", "invalid runtime state",
     "invalid runtime state",
     "report this as a Freya bug with the smallest program that triggers it"},
    {FREYA_DIAG_BUILD_CONFIG, "E1101", "invalid build configuration",
     "invalid build configuration",
     "compare build.frey and deps.frey with the build reference"},
    {FREYA_DIAG_BUILD_MISSING, "E1102", "missing build input",
     "missing build input",
     "check that the named target, entry, and files exist"},
    {FREYA_DIAG_BUILD_SANDBOX, "E1103", "sandbox capability denial",
     "not permitted here",
     "grant the capability in build.frey or remove the restricted operation"},
    {FREYA_DIAG_BUILD_PACKAGE, "E1104", "package or dependency error",
     "package error",
     "check deps.frey and the dependency source"},
    {FREYA_DIAG_BUILD_IO, "E1105", "input/output failure",
     "input/output failure",
     "check the path named in the message and run again"},
    {FREYA_DIAG_BUILD_GRAPH, "E1106", "invalid build graph",
     "invalid build graph",
     "compare the declared targets with the build reference"},
    {FREYA_DIAG_MACRO_EXPANSION, "E1201", "macro expansion error",
     "macro error",
     "check the macro invocation against the macro definition"},
    {FREYA_DIAG_MACRO_COMPTIME, "E1202", "compile-time evaluation failure",
     "compile-time evaluation failed",
     "make the compile-time computation terminate within its limits"},
    {FREYA_DIAG_COMPILER_INTERNAL, "E1302", "compiler internal error",
     "internal error",
     "report this as a Freya bug with the smallest program that triggers it"},
    {FREYA_DIAG_IR_INVALID, "E1303", "invalid intermediate representation",
     "invalid IR",
     "report this as a Freya bug with the smallest program that triggers it"},
    {FREYA_DIAG_CAPTURE_UNDECLARED, "E1401", "capture not declared",
     "capture not declared",
     "name every captured binding in the 'CAPTURE ...' list, or write 'AUTO CAPTURE'"},
    {FREYA_DIAG_CAPTURE_INVALID, "E1402", "invalid capture list",
     "invalid capture",
     "name exactly the local bindings the body uses, each once"},
    {FREYA_DIAG_FFI_UNSAFE_REQUIRED, "E1501", "unsafe expression required",
     "unsafe required",
     "write the operation inside an 'UNSAFE' expression at the FFI boundary"},
    {FREYA_DIAG_FFI_SIGNATURE, "E1502", "invalid FFI signature",
     "invalid FFI signature",
     "use parameter and result types with a C ABI mapping"},
    {FREYA_DIAG_FFI_NATIVE_DECLARATION, "E1503", "invalid native declaration",
     "invalid native declaration",
     "compare the declaration with the embedding reference"},
    {FREYA_DIAG_CONCURRENCY_SEND, "E1601", "value cannot cross a thread boundary",
     "cannot cross a thread boundary",
     "send data, strings, closures, channels, or join handles instead"},
    {FREYA_DIAG_CONCURRENCY_ASYNC, "E1602", "invalid asynchronous use",
     "invalid asynchronous use",
     "await futures inside asynchronous functions, or drive them with block_on"},
    {FREYA_DIAG_CONCURRENCY_SELECT, "E1603", "invalid select statement",
     "invalid select case",
     "write cases as 'CASE value = channel.recv():', "
     "'CASE ok = channel.send(value):', "
     "'CASE AFTER(milliseconds):', or one 'DEFAULT:' arm"},
    {FREYA_DIAG_PATTERN_NON_EXHAUSTIVE, "E1701", "non-exhaustive match",
     "non-exhaustive match",
     "add an arm for the witness pattern, or a wildcard arm"},
    {FREYA_DIAG_PATTERN_INVALID, "E1702", "invalid pattern",
     "invalid pattern",
     "compare the pattern with the pattern grammar in the language reference"},
    {FREYA_DIAG_PATTERN_UNREACHABLE, "E1703", "unreachable pattern",
     "unreachable arm",
     "remove the arm, or move it before the arm that covers it"},
    {FREYA_DIAG_GENERIC_LIMIT, "E1801", "generic instantiation limit",
     "instantiation limit exceeded",
     "reduce the recursive generic expansion"},
    {FREYA_DIAG_LSP_UNLINKED_FILE, "E1901", "file outside the module tree",
     "file outside the module tree",
     "import it from a target entry module, declare it as a target entry in build.frey, or give it a main function"},
    {FREYA_DIAG_CLI_USAGE, "E1902", "command line usage error",
     "usage error",
     "run 'freya --help' for the command list"},
    {FREYA_DIAG_ANNOTATION_INVALID, "E2001", "invalid annotation",
     "invalid annotation",
     "compare the annotation with the annotations reference"},
    {FREYA_DIAG_WARNING_DEPRECATED, "W2002", "deprecated use",
     "deprecated",
     "migrate to the replacement named in the deprecation"},
    {FREYA_DIAG_WARNING_MUST_USE, "W2003", "discarded result",
     "result discarded",
     "bind the result, or discard it explicitly"},
    {FREYA_DIAG_WARNING_TOO_MANY, "W2004", "too many warnings",
     "further warnings are suppressed",
     "fix the first reported warnings, then run again"},
    {FREYA_DIAG_OVERLOAD_INVALID, "E2101",
     "invalid overload declaration", "invalid overload set",
     "declare at least two overload members with distinct "
     "parameter types, one visibility, and one module, and "
     "mark every member 'OVERLOAD'"},
    {FREYA_DIAG_OVERLOAD_AMBIGUOUS, "E2102",
     "ambiguous overload call", "ambiguous overload",
     "change an argument type so exactly one overload "
     "member applies, or bind the member to an annotated "
     "Function value first"},
    {FREYA_DIAG_OVERLOAD_NO_MATCH, "E2103",
     "no matching overload", "no matching overload",
     "change the argument types to match one declared "
     "overload member; overload resolution never converts "
     "between numeric types"},
};

static const FreyaDiagCodeInfo *diag_code_info(FreyaDiagCode code) {
    size_t i;
    for (i = 0; i < sizeof DIAG_CODES / sizeof DIAG_CODES[0]; i++) {
        if (DIAG_CODES[i].code == code) {
            return &DIAG_CODES[i];
        }
    }
    return &DIAG_CODES[0]; /* FREYA_DIAG_INTERNAL */
}

const char *freya_diag_code_name(FreyaDiagCode code) {
    return diag_code_info(code)->name;
}

const char *freya_diag_code_title(FreyaDiagCode code) {
    return diag_code_info(code)->title;
}

const char *freya_diag_code_label(FreyaDiagCode code) {
    return diag_code_info(code)->label;
}

const char *freya_diag_code_help(FreyaDiagCode code) {
    return diag_code_info(code)->help;
}

size_t freya_diag_code_count(void) {
    return sizeof DIAG_CODES / sizeof DIAG_CODES[0];
}

FreyaDiagCode freya_diag_code_at(size_t index) {
    if (index >= freya_diag_code_count()) {
        return FREYA_DIAG_INTERNAL;
    }
    return DIAG_CODES[index].code;
}

/* The shared diagnostic budget (core.h): one choke point in
   diag_add_v caps reported errors and warnings separately,
   so a lexer, checker, or runtime flood is bounded exactly
   as a parser flood always was, and one summary diagnostic
   per severity names how many were suppressed. The summary
   is appended at the first suppression and its message is
   rewritten as the count grows, so the count it names is
   never stale at print time. */
static int diag_is_summary(const FreyaDiag *diag) {
    /* The flag, not the code: a diagnostic added by hand
       with a summary code is an ordinary diagnostic with an
       exact-size message, never rewritten in place. */
    return diag->is_summary;
}

static size_t diag_reported_count(const FreyaDiagList *list,
                                  int is_warning) {
    size_t count = 0;
    size_t i;
    for (i = 0; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        if (diag->is_warning == is_warning &&
            !diag_is_summary(diag)) {
            count++;
        }
    }
    return count;
}

/* The summary message lives in one fixed arena buffer,
   rewritten in place as the count grows: a flood of a
   million suppressed diagnostics must not allocate a
   million message strings on its way to being bounded. */
#define DIAG_SUMMARY_MESSAGE_CAPACITY 128

static void diag_summary_message(char *buffer, int is_warning,
                                 size_t suppressed) {
    snprintf(buffer, DIAG_SUMMARY_MESSAGE_CAPACITY,
             "too many %s; %zu further %s suppressed",
             is_warning ? "warnings" : "errors", suppressed,
             is_warning
                 ? (suppressed == 1 ? "warning" : "warnings")
                 : (suppressed == 1 ? "error" : "errors"));
}

/* Appends the summary for a severity, or rewrites its
   message with the current suppressed count. span and file
   place a new summary at the first suppressed diagnostic;
   an existing summary keeps its place. */
static void diag_note_suppressed_at(FreyaArena *arena,
                                    FreyaDiagList *list,
                                    int is_warning,
                                    FreyaSpan span,
                                    const char *file) {
    size_t suppressed = is_warning ? list->suppressed_warnings
                                   : list->suppressed_errors;
    FreyaDiagCode code = is_warning
                             ? FREYA_DIAG_WARNING_TOO_MANY
                             : FREYA_DIAG_PARSE_TOO_MANY_ERRORS;
    const FreyaDiagCodeInfo *info = diag_code_info(code);
    size_t i;
    for (i = 0; i < list->items.count; i++) {
        FreyaDiag *diag =
            (FreyaDiag *)freya_vec_get(&list->items, i);
        if (diag->is_summary && diag->code == code) {
            diag_summary_message(diag->message, is_warning,
                                 suppressed);
            return;
        }
    }
    {
        FreyaDiag diag;
        memset(&diag, 0, sizeof diag);
        diag.span = span;
        diag.file = file != NULL
                        ? freya_arena_strdup(arena, file)
                        : NULL;
        diag.message = (char *)freya_arena_alloc(
            arena, DIAG_SUMMARY_MESSAGE_CAPACITY);
        diag_summary_message(diag.message, is_warning,
                             suppressed);
        diag.code = info->code;
        diag.code_name = info->name;
        diag.is_warning = is_warning;
        diag.is_summary = 1;
        diag.label = freya_arena_strdup(arena, info->label);
        diag.help = freya_arena_strdup(arena, info->help);
        FREYA_VEC_PUSH(arena, &list->items, FreyaDiag, diag);
    }
}

void freya_diag_note_suppressed(FreyaArena *arena,
                                FreyaDiagList *list,
                                int is_warning) {
    FreyaSpan span = freya_span_make(0, 0, 1, 1);
    const char *file = list->current_file;
    if (is_warning) {
        list->suppressed_warnings++;
    } else {
        list->suppressed_errors++;
    }
    if (list->items.count > 0) {
        const FreyaDiag *last = (const FreyaDiag *)freya_vec_get(
            &list->items, list->items.count - 1);
        span = last->span;
        if (file == NULL) {
            file = last->file;
        }
    }
    diag_note_suppressed_at(arena, list, is_warning, span, file);
}

FreyaDiagMark freya_diag_mark(const FreyaDiagList *list) {
    FreyaDiagMark mark;
    mark.items_count = list->items.count;
    mark.suppressed_errors = list->suppressed_errors;
    mark.suppressed_warnings = list->suppressed_warnings;
    return mark;
}

void freya_diag_rollback(FreyaArena *arena, FreyaDiagList *list,
                         FreyaDiagMark mark) {
    list->items.count = mark.items_count;
    list->suppressed_errors = mark.suppressed_errors;
    list->suppressed_warnings = mark.suppressed_warnings;
    /* A summary that predates the mark may carry a count
       the rolled-back work inflated; refresh it. A summary
       created after the mark was truncated away above, and
       its counter is back to the mark's, so refreshing only
       fires for a summary still present with a nonzero
       count to name. */
    if (list->suppressed_errors > 0) {
        diag_note_suppressed_at(arena, list, 0,
                                freya_span_make(0, 0, 1, 1),
                                list->current_file);
    }
    if (list->suppressed_warnings > 0) {
        diag_note_suppressed_at(arena, list, 1,
                                freya_span_make(0, 0, 1, 1),
                                list->current_file);
    }
}

static void diag_add_v(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, FreyaDiagCode code,
                       const char *expected, const char *found,
                       const char *label, const char *help,
                       const char *note, const char *format,
                       va_list args) {
    /* Exact-size formatting: a diagnostic naming every
       searched std root under a long install path outgrows
       any fixed buffer, and truncating it would drop the
       tail that tells the user what to fix. */
    va_list measure;
    int needed;
    char *buffer;
    FreyaDiag diag;
    const FreyaDiagCodeInfo *info = diag_code_info(code);
    int is_warning = info->name[0] == 'W';
    if (diag_reported_count(list, is_warning) >=
        FREYA_DIAG_REPORT_LIMIT) {
        if (is_warning) {
            list->suppressed_warnings++;
        } else {
            list->suppressed_errors++;
        }
        diag_note_suppressed_at(arena, list, is_warning, span,
                                list->current_file);
        return;
    }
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
    /* Copy the file name into the diagnostic arena like
       the message: current_file is borrowed and can name
       a string in a shorter-lived arena than the list
       (build preparation replays entry diagnostics into
       the caller's list, then frees the entry arena
       before the caller prints). */
    diag.file = list->current_file != NULL
                    ? freya_arena_strdup(arena,
                                         list->current_file)
                    : NULL;
    diag.message = buffer;
    diag.code = info->code;
    diag.code_name = info->name;
    diag.is_warning = is_warning;
    diag.label = freya_arena_strdup(
        arena, label != NULL ? label : info->label);
    diag.help = freya_arena_strdup(
        arena, help != NULL ? help : info->help);
    diag.expected = expected != NULL
                        ? freya_arena_strdup(arena, expected)
                        : NULL;
    diag.found = found != NULL ? freya_arena_strdup(arena, found)
                               : NULL;
    diag.note = note != NULL ? freya_arena_strdup(arena, note)
                             : NULL;
    FREYA_VEC_PUSH(arena, &list->items, FreyaDiag, diag);
}

void freya_diag_add(FreyaArena *arena, FreyaDiagList *list, FreyaSpan span,
                    FreyaDiagCode code, const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, code, NULL, NULL, NULL, NULL,
               NULL, format, args);
    va_end(args);
}

void freya_diag_add_ex(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, FreyaDiagCode code,
                       const char *label, const char *help,
                       const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, code, NULL, NULL, label, help,
               NULL, format, args);
    va_end(args);
}

void freya_diag_add_expected(FreyaArena *arena, FreyaDiagList *list,
                             FreyaSpan span, FreyaDiagCode code,
                             const char *expected, const char *found,
                             const char *label, const char *help,
                             const char *format, ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, code, expected, found, label,
               help, NULL, format, args);
    va_end(args);
}

void freya_diag_add_note(FreyaArena *arena, FreyaDiagList *list,
                         FreyaSpan span, FreyaDiagCode code,
                         const char *label, const char *help,
                         const char *note, const char *format,
                         ...) {
    va_list args;
    va_start(args, format);
    diag_add_v(arena, list, span, code, NULL, NULL, label, help,
               note, format, args);
    va_end(args);
}

int freya_diag_has_errors(const FreyaDiagList *list) {
    size_t i;
    if (list->suppressed_errors > 0) {
        return 1;
    }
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
    if (list->suppressed_warnings > 0) {
        return 1;
    }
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
   line: tabs advance to the next multiple-of-four column,
   control bytes count one column (diag_print_line renders
   them as '?'), and every other codepoint counts its
   terminal cell width, so wide codepoints count two and
   combining marks and format controls count zero. An invalid
   byte counts one column. The span itself is exact in bytes
   and the header column stays the byte column. */
static size_t diag_visual_width(const char *line, size_t start,
                                size_t end) {
    size_t width = 0;
    size_t i = start;
    while (i < end) {
        unsigned char c = (unsigned char)line[i];
        if (c == '\t') {
            width += 4 - (width % 4);
            i++;
        } else if (c < 0x20 || c == 0x7F) {
            width++;
            i++;
        } else {
            uint32_t codepoint = 0;
            size_t step =
                freya_utf8_decode(line + i, end - i, &codepoint);
            if (step == 0) {
                width++;
                i++;
            } else {
                width +=
                    (size_t)freya_utf8_char_width(codepoint);
                i += step;
            }
        }
    }
    return width;
}

/* Diagnostic output accumulates in a buffer flushed in
   large writes. stderr is unbuffered, so printing a
   hostile program's tens of thousands of diagnostics with
   a stdio call per byte and per caret turned each byte
   into a write syscall; the bytes produced are unchanged. */
typedef struct {
    FILE *out;
    char *buffer;
    size_t length;
    size_t capacity;
} DiagOut;

static void diag_out_flush(DiagOut *diag_out) {
    if (diag_out->length > 0) {
        (void)fwrite(diag_out->buffer, 1, diag_out->length,
                     diag_out->out);
        diag_out->length = 0;
    }
}

static void diag_out_append(DiagOut *diag_out, const char *text,
                            size_t length) {
    if (diag_out->length + length > diag_out->capacity) {
        size_t capacity = diag_out->capacity == 0
                              ? 8192
                              : diag_out->capacity;
        while (capacity < diag_out->length + length) {
            capacity *= 2;
        }
        diag_out->buffer = (char *)freya_xrealloc(
            diag_out->buffer, capacity);
        diag_out->capacity = capacity;
    }
    memcpy(diag_out->buffer + diag_out->length, text, length);
    diag_out->length += length;
    if (diag_out->length >= 65536) {
        diag_out_flush(diag_out);
    }
}

static void diag_out_text(DiagOut *diag_out, const char *text) {
    diag_out_append(diag_out, text, strlen(text));
}

static void diag_out_repeat(DiagOut *diag_out, char c,
                            size_t count) {
    char chunk[64];
    memset(chunk, c, sizeof chunk);
    while (count > 0) {
        size_t part = count < sizeof chunk ? count : sizeof chunk;
        diag_out_append(diag_out, chunk, part);
        count -= part;
    }
}

static void diag_out_format(DiagOut *diag_out, const char *format,
                            ...) {
    va_list args;
    va_list measure;
    int needed;
    va_start(args, format);
    va_copy(measure, args);
    needed = vsnprintf(NULL, 0, format, measure);
    va_end(measure);
    if (needed >= 0) {
        size_t length = (size_t)needed;
        if (diag_out->length + length + 1 > diag_out->capacity) {
            size_t capacity = diag_out->capacity == 0
                                  ? 8192
                                  : diag_out->capacity;
            while (capacity < diag_out->length + length + 1) {
                capacity *= 2;
            }
            diag_out->buffer = (char *)freya_xrealloc(
                diag_out->buffer, capacity);
            diag_out->capacity = capacity;
        }
        (void)vsnprintf(diag_out->buffer + diag_out->length,
                        length + 1, format, args);
        diag_out->length += length;
        if (diag_out->length >= 65536) {
            diag_out_flush(diag_out);
        }
    }
    va_end(args);
}

/* Prints one source line with tabs expanded the same way
   diag_visual_width measures them, so carets align. Control
   bytes other than tab render as '?' rather than reaching
   the terminal raw. Ordinary bytes append as one run. */
static void diag_print_line(DiagOut *out, const char *line,
                            size_t start, size_t end) {
    size_t width = 0;
    size_t i = start;
    while (i < end) {
        unsigned char c = (unsigned char)line[i];
        if (c == '\t') {
            size_t spaces = 4 - (width % 4);
            diag_out_repeat(out, ' ', spaces);
            width += spaces;
            i++;
        } else if (c < 0x20 || c == 0x7F) {
            diag_out_append(out, "?", 1);
            width++;
            i++;
        } else {
            size_t run = i;
            while (run < end) {
                unsigned char rc = (unsigned char)line[run];
                uint32_t codepoint = 0;
                size_t step;
                if (rc == '\t' || rc < 0x20 || rc == 0x7F) {
                    break;
                }
                step = freya_utf8_decode(line + run, end - run,
                                         &codepoint);
                if (step == 0) {
                    width++;
                    run++;
                } else {
                    /* Same cell width diag_visual_width
                       measures, so a tab after wide text
                       expands to the column the caret uses. */
                    width += (size_t)freya_utf8_char_width(
                        codepoint);
                    run += step;
                }
            }
            diag_out_append(out, line + i, run - i);
            i = run;
        }
    }
}

void freya_diag_cannot_read(FILE *out, const char *prefix,
                            const char *path) {
    struct stat info;
    const char *reason;
    if (prefix == NULL) {
        prefix = "freya";
    }
    if (path == NULL) {
        path = "?";
    }
    if (stat(path, &info) != 0) {
        reason = strerror(errno);
    } else if (S_ISDIR(info.st_mode)) {
        reason = "Is a directory";
    } else {
        FILE *file = fopen(path, "rb");
        if (file != NULL) {
            fclose(file);
            reason = "read failed";
        } else {
            reason = strerror(errno);
        }
    }
    fprintf(out, "%s: error[E1102]: cannot read '%s': %s\n",
            prefix, path, reason);
}

void freya_diag_print(const FreyaDiagList *list, const char *file_name,
                      FILE *out) {
    freya_diag_print_from(list, file_name, out, 0);
}

void freya_diag_print_from(const FreyaDiagList *list,
                           const char *file_name, FILE *out,
                           size_t from) {
    size_t i;
    /* Diagnostics usually arrive in source order, so the
       line lookup resumes from the previous diagnostic's
       line instead of rescanning the source from the start
       for every diagnostic -- quadratic on a file with a
       diagnostic per line, and on one long line carrying
       thousands of diagnostics. A diagnostic behind the
       cursor or in another source rescans from the start,
       exactly as before. */
    const char *cursor_file = NULL;
    const FreyaDiagSource *cursor_source = NULL;
    size_t cursor_line = 1;
    size_t cursor_line_start = 0;
    size_t cursor_line_end = 0;
    int cursor_valid = 0;
    int cursor_line_end_known = 0;
    DiagOut diag_out;
    diag_out.out = out;
    diag_out.buffer = NULL;
    diag_out.length = 0;
    diag_out.capacity = 0;
    for (i = from; i < list->items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&list->items, i);
        const char *file =
            diag->file != NULL ? diag->file : file_name;
        const FreyaDiagSource *source;
        if (cursor_valid &&
            ((cursor_file == NULL && diag->file == NULL) ||
             (cursor_file != NULL && diag->file != NULL &&
              strcmp(cursor_file, diag->file) == 0))) {
            source = cursor_source;
        } else {
            source = diag_source_for(list, diag->file);
            cursor_file = diag->file;
            cursor_source = source;
            cursor_valid = 1;
            cursor_line = 1;
            cursor_line_start = 0;
            cursor_line_end = 0;
            cursor_line_end_known = 0;
        }
        size_t gutter = 1;
        size_t line_no = diag->span.line;
        diag_out_format(&diag_out, "%s:%zu:%zu: %s[%s]: %s\n",
                        file,
                diag->span.line, diag->span.column,
                diag->is_warning ? "warning" : "error",
                diag->code_name == NULL ? "E0000" : diag->code_name,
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
            size_t line_end = 0;
            int line_end_known = 0;
            if (source == cursor_source &&
                diag->span.line >= cursor_line) {
                current = cursor_line;
                line_start = cursor_line_start;
                at = line_start;
                if (diag->span.line == cursor_line &&
                    cursor_line_end_known) {
                    line_end = cursor_line_end;
                    line_end_known = 1;
                }
            }
            size_t span_start;
            size_t span_end;
            size_t window_start;
            size_t window_end;
            size_t caret_col;
            size_t caret_count;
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
            if (!line_end_known) {
                line_end = line_start;
                while (line_end < source->length &&
                       source->text[line_end] != '\r' &&
                       source->text[line_end] != '\n') {
                    line_end++;
                }
                cursor_line = current;
                cursor_line_start = line_start;
                cursor_line_end = line_end;
                cursor_line_end_known = 1;
            }
            if (current == diag->span.line) {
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
                        /* Shift the window to the line's last
                           160 bytes; the span is inside it,
                           since the unshifted window already
                           ran past the line end. Dumping the
                           whole line here defeated the window
                           for spans near the end. */
                        window_end = line_end;
                        window_start = line_end - 160;
                    }
                }
                diag_out_format(&diag_out, "%*s |\n",
                                (int)gutter, "");
                diag_out_format(&diag_out, "%zu | ",
                                diag->span.line);
                if (window_start > line_start) {
                    diag_out_text(&diag_out, "...");
                }
                diag_print_line(&diag_out, source->text,
                                window_start, window_end);
                if (window_end < line_end) {
                    diag_out_text(&diag_out, "...");
                }
                diag_out_append(&diag_out, "\n", 1);
                caret_col =
                    (window_start > line_start ? 3 : 0) +
                    diag_visual_width(source->text, window_start,
                                      span_start);
                /* Carets stop at the window edge: a span
                   covering a hostile line would otherwise
                   print one caret per byte of the line and
                   rescan it for the width. On a line that
                   fits the window this changes nothing. */
                caret_count = diag_visual_width(
                    source->text, span_start,
                    span_end < window_end ? span_end
                                          : window_end);
                if (caret_count == 0) {
                    caret_count = 1;
                }
                diag_out_format(&diag_out, "%*s | ",
                                (int)gutter, "");
                diag_out_repeat(&diag_out, ' ', caret_col);
                diag_out_repeat(&diag_out, '^', caret_count);
                if (diag->label != NULL) {
                    diag_out_format(&diag_out, " %s",
                                    diag->label);
                }
                diag_out_append(&diag_out, "\n", 1);
            }
        }
        if (diag->expected != NULL) {
            diag_out_format(&diag_out, "%*s = expected: %s\n",
                            (int)gutter, "", diag->expected);
        }
        if (diag->found != NULL) {
            diag_out_format(&diag_out, "%*s = found: %s\n",
                            (int)gutter, "", diag->found);
        }
        if (diag->help != NULL) {
            diag_out_format(&diag_out, "%*s = help: %s\n",
                            (int)gutter, "", diag->help);
        }
        if (diag->note != NULL) {
            /* First line carries the "= note:" marker;
               continuation lines align under the note text
               so a searched-path list reads as one block,
               never as a headline-length one-liner. */
            const char *at = diag->note;
            int first = 1;
            for (;;) {
                const char *newline = strchr(at, '\n');
                size_t length = newline != NULL
                                    ? (size_t)(newline - at)
                                    : strlen(at);
                if (first) {
                    diag_out_format(&diag_out,
                                    "%*s = note: %.*s\n",
                                    (int)gutter, "",
                                    (int)length, at);
                    first = 0;
                } else {
                    diag_out_format(&diag_out,
                                    "%*s =       %.*s\n",
                                    (int)gutter, "",
                                    (int)length, at);
                }
                if (newline == NULL) {
                    break;
                }
                at = newline + 1;
            }
        }
    }
    diag_out_flush(&diag_out);
    free(diag_out.buffer);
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
