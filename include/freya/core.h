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
 *                       value can be main's own integer result,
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
 * "freya: error[E1008]: out of memory" to stderr and exits the process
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
    FREYA_TYPE_INTEGER,
    FREYA_TYPE_FLOAT,
    FREYA_TYPE_I32,
    FREYA_TYPE_U32,
    FREYA_TYPE_U64,
    FREYA_TYPE_F32,
    FREYA_TYPE_CHARACTER, /* one Unicode scalar value, in integer_value */
    FREYA_TYPE_BOOLEAN,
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
    /* Trait object: dynamic Trait<...>. struct_name is the trait name,
       type_args the trait arguments. The runtime value is a shared
       heap object holding the concrete value and its vtable. */
    FREYA_TYPE_DYNAMIC,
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
    FREYA_TYPE_CALLBACK, /* Callback<Function(...) returns T>: persistent
                            FFI callback handle */
    /* Runtime-only heap cell for a reference binding: one slot
       holding the pointee. Never a source type; reference is a
       binding property, not a type. */
    FREYA_TYPE_REFERENCE,
    FREYA_TYPE_ERROR
} FreyaTypeKind;

static inline int freya_kind_is_integer(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_INTEGER || kind == FREYA_TYPE_I32 ||
           kind == FREYA_TYPE_U32 || kind == FREYA_TYPE_U64;
}
static inline int freya_kind_is_signed_integer(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_INTEGER || kind == FREYA_TYPE_I32;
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
   every literal writer (disassembler and assertion display)
   shares. */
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
 * Every diagnostic is structured at its call site: the caller
 * names a FreyaDiagCode, never a bare message, so the code,
 * caret label, and help line are chosen where the error is
 * known, not guessed from the message text later. Rendering
 * is Rust-style: the stable one-line header
 * "file:line:column: error[E0301]: message" comes first,
 * then, when the source text for the file is registered with
 * the list, the offending source line with a caret span under
 * it and a label after the carets, then "= expected:" and
 * "= found:" lines when the call site recorded them, then an
 * "= help:" line. A call site may override the label and help
 * with a concrete fix; NULL takes the code table's default,
 * so every diagnostic renders with both. The lexer registers
 * every source it lexes, so parse, check, and runtime
 * diagnostics for a loaded program all render with carets; a
 * diagnostic whose source was never registered renders as
 * the header, expected/found, and help lines alone.
 * docs/reference/errors.md is the index of these codes. */
typedef enum {
    FREYA_DIAG_INTERNAL = 0,
    FREYA_DIAG_LEX_INVALID_CHARACTER = 101,
    FREYA_DIAG_LEX_UNTERMINATED = 102,
    FREYA_DIAG_LEX_INVALID_ESCAPE = 103,
    FREYA_DIAG_LEX_INVALID_LITERAL = 104,
    FREYA_DIAG_LEX_SOURCE_ENCODING = 105,
    FREYA_DIAG_LEX_LITERAL_RANGE = 106,
    FREYA_DIAG_PARSE_EXPECTED = 201,
    FREYA_DIAG_PARSE_UNEXPECTED = 202,
    FREYA_DIAG_PARSE_REMOVED_SPELLING = 203,
    FREYA_DIAG_PARSE_TOO_DEEP = 204,
    FREYA_DIAG_PARSE_INVALID_DECLARATION = 205,
    FREYA_DIAG_PARSE_TOO_MANY_ERRORS = 206,
    FREYA_DIAG_PARSE_MODULE_ACCESS = 207,
    FREYA_DIAG_PARSE_FORMAT_SPEC = 208,
    FREYA_DIAG_PARSE_VISIBILITY = 209,
    FREYA_DIAG_NAME_UNKNOWN_VARIABLE = 301,
    FREYA_DIAG_NAME_UNKNOWN_FUNCTION = 302,
    FREYA_DIAG_NAME_UNKNOWN_TYPE = 303,
    FREYA_DIAG_NAME_UNKNOWN_MEMBER = 304,
    FREYA_DIAG_NAME_DUPLICATE = 305,
    FREYA_DIAG_NAME_SHADOW = 306,
    FREYA_DIAG_TYPE_MISMATCH = 401,
    FREYA_DIAG_TYPE_INVALID = 402,
    FREYA_DIAG_TYPE_ARGUMENT_COUNT = 403,
    FREYA_DIAG_TYPE_BOUND = 404,
    FREYA_DIAG_TYPE_OPERATOR = 405,
    FREYA_DIAG_TYPE_RECURSIVE = 406,
    FREYA_DIAG_TYPE_CANNOT_INFER = 407,
    FREYA_DIAG_TYPE_MISSING_ANNOTATION = 408,
    FREYA_DIAG_TYPE_MISSING_RETURN = 409,
    FREYA_DIAG_TYPE_REQUIREMENT = 410,
    FREYA_DIAG_TYPE_MUST_USE = 411,
    FREYA_DIAG_ARG_COUNT = 501,
    FREYA_DIAG_ARG_NAMED = 502,
    FREYA_DIAG_ARG_NOT_CALLABLE = 503,
    FREYA_DIAG_MUTABILITY_IMMUTABLE = 601,
    FREYA_DIAG_MUTABILITY_RECEIVER = 602,
    FREYA_DIAG_PRIVACY_PRIVATE = 701,
    FREYA_DIAG_CONSTRUCTOR_INVALID = 801,
    FREYA_DIAG_CONSTRUCTOR_FIELDS = 802,
    FREYA_DIAG_MODULE_NOT_FOUND = 901,
    FREYA_DIAG_MODULE_CYCLE = 902,
    FREYA_DIAG_MODULE_NO_EXPORT = 903,
    FREYA_DIAG_MODULE_INVALID_IMPORT = 904,
    FREYA_DIAG_MODULE_AMBIGUOUS = 905,
    FREYA_DIAG_MODULE_DUPLICATE = 906,
    FREYA_DIAG_RUNTIME_ARITHMETIC = 1001,
    FREYA_DIAG_RUNTIME_BOUNDS = 1002,
    FREYA_DIAG_RUNTIME_ASSERTION = 1003,
    FREYA_DIAG_RUNTIME_RECURSION = 1004,
    FREYA_DIAG_RUNTIME_CONVERSION = 1005,
    FREYA_DIAG_RUNTIME_NATIVE = 1006,
    FREYA_DIAG_RUNTIME_FAILURE = 1007,
    FREYA_DIAG_RUNTIME_RESOURCE = 1008,
    FREYA_DIAG_RUNTIME_CONCURRENCY = 1009,
    FREYA_DIAG_RUNTIME_INVALID = 1010,
    FREYA_DIAG_BUILD_CONFIG = 1101,
    FREYA_DIAG_BUILD_MISSING = 1102,
    FREYA_DIAG_BUILD_SANDBOX = 1103,
    FREYA_DIAG_BUILD_PACKAGE = 1104,
    FREYA_DIAG_BUILD_IO = 1105,
    FREYA_DIAG_BUILD_GRAPH = 1106,
    FREYA_DIAG_MACRO_EXPANSION = 1201,
    FREYA_DIAG_MACRO_COMPTIME = 1202,
    FREYA_DIAG_COMPILER_INTERNAL = 1302,
    FREYA_DIAG_IR_INVALID = 1303,
    FREYA_DIAG_CAPTURE_UNDECLARED = 1401,
    FREYA_DIAG_CAPTURE_INVALID = 1402,
    FREYA_DIAG_FFI_UNSAFE_REQUIRED = 1501,
    FREYA_DIAG_FFI_SIGNATURE = 1502,
    FREYA_DIAG_FFI_NATIVE_DECLARATION = 1503,
    FREYA_DIAG_CONCURRENCY_SEND = 1601,
    FREYA_DIAG_CONCURRENCY_ASYNC = 1602,
    FREYA_DIAG_CONCURRENCY_SELECT = 1603,
    FREYA_DIAG_PATTERN_NON_EXHAUSTIVE = 1701,
    FREYA_DIAG_PATTERN_INVALID = 1702,
    FREYA_DIAG_PATTERN_UNREACHABLE = 1703,
    FREYA_DIAG_GENERIC_LIMIT = 1801,
    FREYA_DIAG_LSP_UNLINKED_FILE = 1901,
    FREYA_DIAG_CLI_USAGE = 1902,
    FREYA_DIAG_ANNOTATION_INVALID = 2001,
    FREYA_DIAG_WARNING_DEPRECATED = 2002,
    FREYA_DIAG_WARNING_MUST_USE = 2003,
    FREYA_DIAG_WARNING_TOO_MANY = 2004,
    FREYA_DIAG_OVERLOAD_INVALID = 2101,
    FREYA_DIAG_OVERLOAD_AMBIGUOUS = 2102,
    FREYA_DIAG_OVERLOAD_NO_MATCH = 2103,
} FreyaDiagCode;

typedef struct {
    FreyaSpan span;
    const char *file; /* defining module path, or NULL */
    char *message;
    FreyaDiagCode code;
    const char *code_name; /* "E0301" or "W2002", from the table */
    int is_warning; /* W codes: reported, never blocks the build */
    int is_summary; /* the budget summary; message is rewritten
                       in place as the suppressed count grows */
    char *label;    /* text after the caret span */
    char *help;     /* suggestion line */
    char *expected; /* expected type or token, or NULL */
    char *found;    /* found type or token, or NULL */
    char *note;     /* multi-line context block, or NULL;
                       rendered as "= note:" with continuation
                       lines aligned under the note text, for
                       detail (searched paths) that must not
                       inflate the headline into a one-liner */
} FreyaDiag;

/* The code table: one row per FreyaDiagCode. */
const char *freya_diag_code_name(FreyaDiagCode code);
const char *freya_diag_code_title(FreyaDiagCode code);
const char *freya_diag_code_label(FreyaDiagCode code);
const char *freya_diag_code_help(FreyaDiagCode code);
/* Every code in table order, for tools and the error index. */
size_t freya_diag_code_count(void);
FreyaDiagCode freya_diag_code_at(size_t index);

/* One registered source text, keyed by file path (NULL keys
   the anonymous source of a bare lex/parse/check call). The
   text is an arena copy, so it outlives the caller's buffer. */
typedef struct {
    const char *file;
    const char *text;
    size_t length;
} FreyaDiagSource;

/* The shared diagnostic budget: at most this many errors
   and this many warnings are reported in one list, however
   many stages (lexer, parser, checker, runtime) contribute.
   Further diagnostics of a severity are counted in the
   list's suppressed counters and named by one summary
   diagnostic (E0206 for errors, W2004 for warnings) whose
   message always carries the current suppressed count.
   Warnings never consume the error budget, so a warning
   flood cannot suppress a later error. Suppressed
   diagnostics still count for freya_diag_has_errors and
   freya_diag_has_warnings, so exit codes do not change
   when the budget is reached. */
#define FREYA_DIAG_REPORT_LIMIT 32

typedef struct {
    FreyaVec items;   /* FreyaDiag */
    FreyaVec sources; /* FreyaDiagSource */
    const char *current_file; /* stamped onto new diagnostics */
    size_t suppressed_errors;   /* past the budget, summarized */
    size_t suppressed_warnings; /* past the budget, summarized */
} FreyaDiagList;

/* A rollback point for speculative work (a parser trying a
   construct, a cleanup whose failure is suppressed under an
   earlier one): freya_diag_rollback truncates the list to
   the mark and restores the suppressed counters, refreshing
   a summary message the rolled-back work had updated.
   Truncating items.count directly would desync the budget. */
typedef struct {
    size_t items_count;
    size_t suppressed_errors;
    size_t suppressed_warnings;
} FreyaDiagMark;

void freya_diag_init(FreyaDiagList *list);
/* Registers source text for caret rendering under file (NULL
   for the anonymous source). Registering the same file again
   replaces its text, so a REPL re-lexing one name renders the
   latest input. */
void freya_diag_add_source(FreyaArena *arena, FreyaDiagList *list,
                           const char *file, const char *source,
                           size_t length);
void freya_diag_add(FreyaArena *arena, FreyaDiagList *list, FreyaSpan span,
                    FreyaDiagCode code, const char *format, ...);
/* freya_diag_add with an explicit caret label and help line;
   either may be NULL for the code table's default. */
void freya_diag_add_ex(FreyaArena *arena, FreyaDiagList *list,
                       FreyaSpan span, FreyaDiagCode code,
                       const char *label, const char *help,
                       const char *format, ...);
/* freya_diag_add_ex with structured expected/found values,
   rendered as their own lines; either may be NULL. */
void freya_diag_add_expected(FreyaArena *arena, FreyaDiagList *list,
                             FreyaSpan span, FreyaDiagCode code,
                             const char *expected, const char *found,
                             const char *label, const char *help,
                             const char *format, ...);
/* freya_diag_add_ex with a note block; note may contain
   newlines and may be NULL. */
void freya_diag_add_note(FreyaArena *arena, FreyaDiagList *list,
                         FreyaSpan span, FreyaDiagCode code,
                         const char *label, const char *help,
                         const char *note, const char *format, ...);
FreyaDiagMark freya_diag_mark(const FreyaDiagList *list);
void freya_diag_rollback(FreyaArena *arena, FreyaDiagList *list,
                         FreyaDiagMark mark);
/* Records one diagnostic the caller suppressed itself
   because its own stage budget is spent (the parser past
   its error cap), without adding it: the suppressed counter
   and the summary diagnostic account for it exactly as if
   freya_diag_add had refused it. The summary inherits the
   span and file of the last reported diagnostic. */
void freya_diag_note_suppressed(FreyaArena *arena,
                                FreyaDiagList *list, int is_warning);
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

/* Prints "<prefix>: error[E1102]: cannot read '<path>': <reason>"
   with the operating-system reason, distinguishing a missing
   file, a directory, and a permission failure. For command-line
   surfaces that know a read failed but not why. */
void freya_diag_cannot_read(FILE *out, const char *prefix,
                            const char *path);

int freya_source_is_clean(const char *source, size_t length,
                          size_t *bad_offset);

#ifdef __cplusplus
}
#endif

#endif
