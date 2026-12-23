#ifndef FREYA_CORE_H
#define FREYA_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return conventions across the public headers. Each function
 * also documents its own contract; this table is the summary
 * embedders can rely on when reading a signature cold.
 *
 *   int, predicate      1 for true, 0 for false:
 *                       freya_type_equal, freya_check,
 *                       freya_diag_has_errors,
 *                       freya_source_is_clean,
 *                       freya_jit_analyze / freya_jit_eligible,
 *                       freya_jit_code_has_unwind, and the
 *                       freya_kind_is_* inline helpers.
 *   int, status         0 on success, nonzero on failure:
 *                       freya_load_program (1 program error,
 *                       2 entry file unreadable),
 *                       freya_load_program_source (1 only),
 *                       the freya_*_command tool entries
 *                       (1 program/formatting error, 2 usage
 *                       or file error), freya_vm_run_test
 *                       (1 on any failure), and the JIT
 *                       runtime helpers freya_jit_op_* (0, or
 *                       -1 with the failure already recorded).
 *                       freya_vm_run is the exception that
 *                       proves the rule: it returns the
 *                       process exit status, so a nonzero
 *                       value can be main's own int result,
 *                       not only the 1 of a runtime error.
 *   pointer             NULL on failure, diagnostics appended
 *                       where a FreyaDiagList is taken:
 *                       freya_compile, freya_format_source.
 *                       freya_jit_compile returns NULL when
 *                       the function is ineligible or
 *                       executable memory is unavailable;
 *                       that is a fallback signal, not an
 *                       error, and carries no diagnostic.
 *   pointer, never NULL allocation failure is fatal (below):
 *                       freya_arena_new, freya_arena_alloc,
 *                       freya_arena_strdup / _strndup,
 *                       freya_vec_push, freya_vec_get (a
 *                       borrowed slot), and the FreyaValue
 *                       constructors in freya/value.h, which
 *                       return an owned value by value.
 *                       freya_type_name and
 *                       freya_type_mangled_name return the
 *                       caller's buffer.
 *   struct by value     best-effort result plus diagnostics:
 *                       freya_lex always produces a token
 *                       stream and freya_parse a possibly
 *                       partial program; the caller checks
 *                       freya_diag_has_errors before using
 *                       either.
 *   size_t / counts     plain measurements with no failure
 *                       channel: bytecode instruction length,
 *                       JIT maximum stack, GC and runtime
 *                       counters.
 *
 * Out of memory is fatal. The arena, the runtime heap, and
 * the compiler and VM buffers have no failure channel, so an
 * allocation failure -- or a size that overflows size_t
 * arithmetic, checked before allocating -- prints
 * "freya: out of memory" to stderr and exits the process
 * with status 2, from every library. Embedders that must
 * survive allocation failure need to run Freya in a child
 * process; there is no recoverable-OOM mode. The exceptions
 * are the ones documented above: freya_jit_compile reports
 * unavailable executable memory as NULL (the VM runs the
 * function instead), and file-reading paths report an
 * unreadable file through their status return. */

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
    /* Async task state: Future<T> is a heap value holding a
       suspended async frame or a ready result; Task<T> is a
       spawned future with cancellation. Channel<T> and
       JoinHandle<T> are heap handles to native synchronized
       state. ptr is an opaque C pointer (FFI only). */
    FREYA_TYPE_FUTURE,
    FREYA_TYPE_TASK,
    FREYA_TYPE_CHANNEL,
    FREYA_TYPE_JOIN_HANDLE,
    FREYA_TYPE_PTR,
    FREYA_TYPE_PARAM,
    FREYA_TYPE_MACRO, /* macro invocation in type position;
                         expanded before checking */
    FREYA_TYPE_CALLBACK, /* Callback<Function(...) -> T>: persistent
                            FFI callback handle */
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

/* Source span: byte offset/length plus 1-based line and column.
   macro_origin is 0 for source tokens and the expansion id for
   tokens a macro transcriber introduced; hygiene renaming uses
   it to tell macro-introduced bindings from call-site ones. */
typedef struct {
    size_t offset;
    size_t length;
    size_t line;
    size_t column;
    int macro_origin;
} FreyaSpan;

static inline FreyaSpan freya_span_make(size_t offset, size_t length,
                                        size_t line, size_t column) {
    FreyaSpan span;
    span.offset = offset;
    span.length = length;
    span.line = line;
    span.column = column;
    span.macro_origin = 0;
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

/* String interner: returns the canonical arena copy of
   data[0..length), so equal byte strings interned in one
   arena are the same pointer and name comparisons can test
   pointer equality first. The lexer interns identifiers and
   string literals, which repeat heavily in real programs:
   one copy is stored instead of one per occurrence. The
   returned text is NUL-terminated after length bytes (the
   bytes themselves may contain NUL) and must be treated as
   immutable, like every arena string. */
const char *freya_arena_intern(FreyaArena *arena, const char *data,
                               size_t length);

/* Interner accounting for tests and embedders: requests is
   every intern call, unique the distinct strings stored,
   and bytes_saved the arena bytes duplicate requests did
   not allocate (length + 1 each). */
typedef struct {
    size_t requests;
    size_t unique;
    size_t bytes_saved;
} FreyaInternStats;

FreyaInternStats freya_arena_intern_stats(const FreyaArena *arena);

/* Escapes one byte for a double-quoted string literal, writing
   into out (at least 5 bytes) and returning the byte count.
   Quote, backslash, and the whitespace controls use their
   named escapes; other control bytes use \xNN. Printable
   bytes pass through, and bytes at or above 0x80 pass through
   unless ascii_only is set, in which case they use \xNN so
   the literal is plain ASCII. This is the one escape table
   every literal writer (disassembler, assertion display, C++
   code generation) shares. */
size_t freya_escape_byte(unsigned char byte, int ascii_only,
                         char out[5]);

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

/* Diagnostics: user-facing errors with source locations.
 * Rendering is Rust-style: the stable one-line header
 * "file:line:column: error[CODE]: message" comes first, then,
 * when the source text for the file is registered with the
 * list, the offending source line with a caret span under it,
 * an optional label after the carets, and an optional help
 * line ("= help: ...", which is where did-you-mean
 * suggestions live). The lexer registers every source it
 * lexes, so parse, check, and runtime diagnostics for a
 * loaded program all render with carets; a diagnostic whose
 * source was never registered renders as the header alone. */
typedef struct {
    FreyaSpan span;
    const char *file; /* defining module path, or NULL */
    char *message;
    const char *code; /* stable code, e.g. "E0001" or "W0001" */
    int is_warning;   /* warning: reported, never blocks the build */
    char *label;      /* text after the caret span, or NULL */
    char *help;       /* suggestion line, or NULL */
} FreyaDiag;

/* One registered source text, keyed by file path (NULL keys
   the anonymous source of a bare lex/parse/check call). The
   text is an arena copy, so it outlives the caller's buffer. */
typedef struct {
    const char *file;
    const char *text;
    size_t length;
} FreyaDiagSource;

typedef struct {
    FreyaVec items;   /* FreyaDiag */
    FreyaVec sources; /* FreyaDiagSource */
    const char *current_file; /* stamped onto new diagnostics */
} FreyaDiagList;

void freya_diag_init(FreyaDiagList *list);
/* Registers source text for caret rendering under file (NULL
   for the anonymous source). Registering the same file again
   replaces its text, so a REPL re-lexing one name renders the
   latest input. */
void freya_diag_add_source(FreyaArena *arena, FreyaDiagList *list,
                           const char *file, const char *source,
                           size_t length);
void freya_diag_add(FreyaArena *arena, FreyaDiagList *list, FreyaSpan span,
                    const char *format, ...);
/* freya_diag_add with an explicit caret label and help line;
   either may be NULL. A "; did you mean 'x'?" tail in the
   formatted message also becomes the help line when help is
   NULL, so existing suggestion messages render both ways. */
void freya_diag_add_ex(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, const char *label,
                       const char *help, const char *format, ...);
/* Adds a diagnostic with an explicit stable code. A code
   starting with 'W' is a warning: it renders as warning[CODE],
   freya_diag_has_errors ignores it, and the program still runs.
   Any other code is an error. */
void freya_diag_add_coded(FreyaArena *arena, FreyaDiagList *list,
                          FreyaSpan span, const char *code,
                          const char *label, const char *help,
                          const char *format, ...);
int freya_diag_has_errors(const FreyaDiagList *list);
int freya_diag_has_warnings(const FreyaDiagList *list);
void freya_diag_print(const FreyaDiagList *list, const char *file_name,
                      FILE *out);
/* Prints only diagnostics from index `from` on, so a caller that
   already printed warnings can print later runtime errors
   without repeating them. */
void freya_diag_print_from(const FreyaDiagList *list,
                           const char *file_name, FILE *out,
                           size_t from);

/* Returns 1 when the byte range is valid UTF-8 with no NUL bytes.
   On failure, *bad_offset receives the first offending byte offset. */
int freya_source_is_clean(const char *source, size_t length,
                          size_t *bad_offset);

#ifdef __cplusplus
}
#endif

#endif
