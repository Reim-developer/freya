#ifndef FREYA_CORE_H
#define FREYA_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Types. void is an ordinary type kind, not a special case. */
typedef enum {
    FREYA_TYPE_VOID,
    FREYA_TYPE_INT,
    FREYA_TYPE_FLOAT,
    FREYA_TYPE_I32,
    FREYA_TYPE_U32,
    FREYA_TYPE_U64,
    FREYA_TYPE_F32,
    FREYA_TYPE_CHAR, /* one Unicode scalar value, in int_value */
    FREYA_TYPE_BOOL,
    FREYA_TYPE_STRING,
    FREYA_TYPE_ARRAY,
    FREYA_TYPE_STRUCT,
    FREYA_TYPE_ENUM,
    FREYA_TYPE_RANGE,
    FREYA_TYPE_FUNCTION,
    FREYA_TYPE_TUPLE, /* element types in params */
    FREYA_TYPE_ITERATOR,
    FREYA_TYPE_MAP, /* type_args: key, value */
    FREYA_TYPE_SET, /* type_args: element */
    /* Trait object: dyn Trait<...>. struct_name is the trait name,
       type_args the trait arguments. The runtime value is a shared
       heap object holding the concrete value and its vtable. */
    FREYA_TYPE_DYN,
    FREYA_TYPE_CELL,
    FREYA_TYPE_PARAM,
    FREYA_TYPE_ERROR
} FreyaTypeKind;

static inline int freya_kind_is_integer(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_INT || kind == FREYA_TYPE_I32 ||
           kind == FREYA_TYPE_U32 || kind == FREYA_TYPE_U64;
}
static inline int freya_kind_is_signed_integer(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_INT || kind == FREYA_TYPE_I32;
}
static inline int freya_kind_is_float(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_FLOAT || kind == FREYA_TYPE_F32;
}
static inline int freya_kind_is_numeric(FreyaTypeKind kind) {
    return freya_kind_is_integer(kind) || freya_kind_is_float(kind);
}

/* Source span: byte offset/length plus 1-based line and column. */
typedef struct {
    size_t offset;
    size_t length;
    size_t line;
    size_t column;
} FreyaSpan;

static inline FreyaSpan freya_span_make(size_t offset, size_t length,
                                        size_t line, size_t column) {
    FreyaSpan span;
    span.offset = offset;
    span.length = length;
    span.line = line;
    span.column = column;
    return span;
}

/* Bump allocator: every allocation is released at once by freya_arena_free.
   The arena holds compile-time data only (AST, types, diagnostics) and
   is bounded by source size. Runtime heap values are reference-counted
   instead; see freya/value.h. */
typedef struct FreyaArena FreyaArena;

FreyaArena *freya_arena_new(void);
void freya_arena_free(FreyaArena *arena);
/* Zero-initialized; exits the process on allocation failure or on
   a size that overflows size_t arithmetic. */
void *freya_arena_alloc(FreyaArena *arena, size_t size);
char *freya_arena_strndup(FreyaArena *arena, const char *data, size_t length);
char *freya_arena_strdup(FreyaArena *arena, const char *text);

/* Growable vector backed by the arena. Growth allocates a fresh buffer and
   abandons the old one to the arena, which keeps ownership trivial. */
typedef struct {
    void *items;
    size_t count;
    size_t capacity;
    size_t elem_size;
} FreyaVec;

void freya_vec_init(FreyaVec *vec, size_t elem_size);
void *freya_vec_push(FreyaArena *arena, FreyaVec *vec);
/* Appends count elements from items with one memcpy, growing the
   buffer once. items must not point into the vector itself, since
   growth abandons the old buffer. */
void freya_vec_append(FreyaArena *arena, FreyaVec *vec,
                      const void *items, size_t count);
void *freya_vec_get(const FreyaVec *vec, size_t index);

#define FREYA_VEC_PUSH(arena, vec, type, value)                                \
    do {                                                                       \
        type *slot_ = (type *)freya_vec_push((arena), (vec));                  \
        *slot_ = (value);                                                      \
    } while (0)

/* Diagnostics: user-facing errors with source locations. */
typedef struct {
    FreyaSpan span;
    const char *file; /* defining module path, or NULL */
    char *message;
} FreyaDiag;

typedef struct {
    FreyaVec items; /* FreyaDiag */
    const char *current_file; /* stamped onto new diagnostics */
} FreyaDiagList;

void freya_diag_init(FreyaDiagList *list);
void freya_diag_add(FreyaArena *arena, FreyaDiagList *list, FreyaSpan span,
                    const char *format, ...);
int freya_diag_has_errors(const FreyaDiagList *list);
void freya_diag_print(const FreyaDiagList *list, const char *file_name,
                      FILE *out);

/* Returns 1 when the byte range is valid UTF-8 with no NUL bytes.
   On failure, *bad_offset receives the first offending byte offset. */
int freya_source_is_clean(const char *source, size_t length,
                          size_t *bad_offset);

#endif
