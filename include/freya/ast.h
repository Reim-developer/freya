#ifndef FREYA_AST_H
#define FREYA_AST_H

#include "freya/core.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Adding a node kind: every walk below switches or recurses on
 * these kinds by hand, so a new kind is not done until each
 * relevant walk handles it (or is shown not to need it).
 *
 * FreyaExprKind:
 *   parser.c            parse_primary / parse_expr produce it
 *   loader.c            rewrite_expr (name qualification)
 *   checker_expr.c      check_expr_inner (typing, annotation)
 *   checker_core.c, checker_dynamic.c, checker_traits.c
 *                       method-call and operator dispatch
 *   monomorphize.c      clone_expr and rewrite_expr
 *   compiler.c          compile_expr (bytecode emission)
 * FreyaStmtKind:
 *   parser.c            parse_stmt produces it
 *   loader.c            rewrite_stmt / rewrite_block
 *   checker.c           check_stmt
 *   monomorphize.c      clone_stmt and rewrite_stmt
 *   compiler.c          compile_stmt / compile_block
 * FreyaPatternKind:
 *   parser.c            parse_pattern produces it
 *   loader.c            rewrite_pattern
 *   checker_patterns.c  validate_pattern and the usefulness
 *                       (exhaustiveness) matrix walks
 *   monomorphize.c      clone_pattern (structural: a new child
 *                       field must be cloned there)
 *   compiler.c          compile_pattern_test and
 *                       compile_pattern_bindings
 * FreyaTypeKind (in freya/core.h, walked through FreyaType):
 *   parser.c            parse_type produces it
 *   parser/type.c       freya_type_equal, freya_type_name,
 *                       freya_type_mangled_name
 *   loader.c            rewrite_type
 *   checker.c           freya_checker_validate_type
 *   checker_patterns.c  substituted
 *   monomorphize.c      clone_type, rewrite_type, and
 *                       parse_mangled_type (mangled names)
 *   compiler.c          emit_zero_value and the reflection
 *                       snapshot walks
 * A new declaration kind additionally touches the loader merge
 * and qualification walks, checker.c declaration validation,
 * monomorphize.c rewrite_function / rewrite_struct /
 * rewrite_enum, and compiler.c reflect_snapshot.
 * The formatter (src/tools/format.c) is token-based and the
 * JIT eligibility scan is bytecode-based; neither walks the
 * AST, so neither needs a new kind. */

/* Total AST depth budget for the recursive walks after
   parsing (loader rewrite, checker, compiler), counted in
   tree levels below the function body: the same 512 as the
   parser's chain/block bound (src/parser/internal.h), now
   applied to the whole tree instead of each dimension
   alone. Combined maxima (512 nested blocks around a
   512-term chain) build trees far deeper than either
   parser bound, and the walks overflow a small stack on
   them: the checker frames alone are over a kilobyte per
   level. The checker enforces the bound with a diagnostic.
   A tree at the bound in one dimension (a 512-term chain,
   511 nested blocks) still compiles. */
#define FREYA_MAX_AST_DEPTH 512

typedef struct FreyaType {
    FreyaTypeKind kind;
    struct FreyaType *elem; /* array element type */
    const char *struct_name; /* struct name, or type parameter name */
    const char *module_alias; /* qualifier before module resolution */
    FreyaVec type_args; /* FreyaType* for generic struct types */
    FreyaVec params; /* FreyaType* for function types */
    struct FreyaType *return_type; /* function types */
    int binding_is_mutable; /* function-type parameter/return mode */
    int binding_is_reference; /* function-type parameter/return mode */
    /* SHARED form of an array, map, set, or dynamic type:
       assignment aliases one heap object and every mutation
       is visible through every alias. The bare form is a
       value container: assignment may share the spine only
       as copy-on-write, and no mutation through one binding
       is observable through another. No other kind carries
       the flag. */
    int is_shared;
    FreyaSpan span;
} FreyaType;

int freya_type_equal(const FreyaType *a, const FreyaType *b);
/* Writes a human-readable type name into buffer; returns buffer. */
char *freya_type_name(const FreyaType *type, char *buffer, size_t size);
/* An internal qualified declaration name ("alias.Name", the
   loader's join) in source form ("alias::Name") for
   diagnostics; a bare name is copied unchanged. The dot
   form is internal and must never reach the user, whose
   module access spelling is '::'. */
char *freya_display_qualified_name(const char *name, char *buffer,
                                   size_t size);
/* Compact name with no spaces, used for monomorphized and method
   function names: Box<integer>, integer[], Maybe<string>. */
char *freya_type_mangled_name(const FreyaType *type, char *buffer,
                              size_t size);

typedef enum {
    FREYA_EXPR_INTEGER,
    FREYA_EXPR_FLOAT,
    FREYA_EXPR_BOOLEAN,
    FREYA_EXPR_STRING,
    FREYA_EXPR_NAME,
    FREYA_EXPR_UNARY,
    FREYA_EXPR_BINARY,
    FREYA_EXPR_CALL,
    FREYA_EXPR_INDEX,
    FREYA_EXPR_FIELD,
    FREYA_EXPR_ARRAY_LITERAL,
    FREYA_EXPR_CONSTRUCTION,
    FREYA_EXPR_CONDITIONAL,
    FREYA_EXPR_SLICE,
    FREYA_EXPR_RANGE,
    FREYA_EXPR_ENUM_VARIANT,
    FREYA_EXPR_MATCH,
    FREYA_EXPR_METHOD_CALL,
    FREYA_EXPR_LAMBDA,
    FREYA_EXPR_FUNCTION_REF,
    FREYA_EXPR_TUPLE,     /* elements in args */
    FREYA_EXPR_OTHERWISE, /* expr otherwise error/absent, operand in left */
    FREYA_EXPR_INTERPOLATE, /* parts in interp_parts, exprs in args */
    FREYA_EXPR_COLLECTION_LITERAL, /* Map<K, V> { k: v } or Set<T> { x };
                                     entries flattened in args */
    FREYA_EXPR_DYNAMIC_COERCE, /* explicit AS conversion to dynamic Trait;
                             operand in left, vtable in dynamic_vtable */
    FREYA_EXPR_AWAIT,     /* operand Future<T>/Task<T> in left */
    FREYA_EXPR_UNSAFE,    /* unsafe boundary marker, operand in left */
    FREYA_EXPR_CONVERT, /* source AS TargetType; operand in left,
                           target in convert_type, custom Convert
                           method in convert_method after checking */
} FreyaExprKind;

typedef enum {
    FREYA_OP_NEG,
    FREYA_OP_NOT,
    FREYA_OP_ADD,
    FREYA_OP_SUB,
    FREYA_OP_MUL,
    FREYA_OP_DIV,
    FREYA_OP_MOD,
    FREYA_OP_EQ,
    FREYA_OP_NE,
    FREYA_OP_LT,
    FREYA_OP_LE,
    FREYA_OP_GT,
    FREYA_OP_GE,
    FREYA_OP_AND,
    FREYA_OP_OR,
    FREYA_OP_BIT_AND,
    FREYA_OP_BIT_OR,
    FREYA_OP_BIT_XOR,
    FREYA_OP_BIT_NOT,
    FREYA_OP_SHL,
    FREYA_OP_SHR,
    FREYA_OP_POW,
    FREYA_OP_FLOOR_DIV,
    FREYA_OP_IN,
    FREYA_OP_NOT_IN,
    FREYA_OP_POS,
    FREYA_OP_IDENTICAL,
    FREYA_OP_NOT_IDENTICAL
} FreyaOp;

/* Native primitives, called as builtin::name(...) only from
   standard library modules. User programs see the closed list
   of language builtins (exit, args, env, thread_spawn); every
   other primitive is reachable only through its public
   std::<module> wrapper. The checker resolves the name to one
   of these; NONE means not a std call. */
typedef enum {
    FREYA_STD_NONE = 0,
    FREYA_STD_READ_FILE,
    FREYA_STD_WRITE_FILE,
    FREYA_STD_READ_LINE,
    FREYA_STD_ARGS,
    FREYA_STD_ENV,
    FREYA_STD_TIME_NOW,
    FREYA_STD_SLEEP_MS,
    FREYA_STD_RANDOM_SEED,
    FREYA_STD_RANDOM_INTEGER,
    FREYA_STD_EXIT,
    FREYA_STD_STRING_FROM_BYTES,
    FREYA_STD_JSON_PARSE,
    FREYA_STD_JSON_STRINGIFY,
    FREYA_STD_READ_TEXT_FILE,
    FREYA_STD_WRITE_TEXT_FILE,
    /* Controlled reflection primitives; see std/reflect.frey. */
    FREYA_STD_REFLECT_TYPE_NAMES,
    FREYA_STD_REFLECT_TYPE_INFO,
    FREYA_STD_REFLECT_TYPE_NAME,
    FREYA_STD_REFLECT_GET_FIELD,
    FREYA_STD_REFLECT_CALL_DYNAMIC,
    FREYA_STD_REFLECT_TO_JSON,
    FREYA_STD_REFLECT_FROM_JSON,
    /* Async runtime, threads, channels, and the FFI pointer
       primitives. Generic ones (asynchronous_spawn_task,
       asynchronous_block_on_task, thread_spawn, async_recv) take
       their element type from the argument or an explicit type
       argument; see checker_args.c. */
    FREYA_STD_ASYNC_SLEEP,
    FREYA_STD_ASYNC_YIELD,
    FREYA_STD_ASYNC_SPAWN_TASK,
    FREYA_STD_ASYNC_BLOCK_ON_TASK,
    FREYA_STD_CHANNEL,
    FREYA_STD_THREAD_SPAWN,
    FREYA_STD_ASYNC_RECV,
    FREYA_STD_ASYNC_READ_FILE,
    FREYA_STD_ASYNC_SEND,
    FREYA_STD_ASYNC_WRITE_FILE,
    FREYA_STD_FFI_NULL,
    FREYA_STD_FFI_ALLOC,
    FREYA_STD_FFI_FREE,
    FREYA_STD_FFI_PTR_ADD,
    FREYA_STD_FFI_READ_INTEGER,
    FREYA_STD_FFI_WRITE_INTEGER,
    FREYA_STD_FFI_READ_FLOAT,
    FREYA_STD_FFI_WRITE_FLOAT,
    FREYA_STD_FFI_READ_BYTE,
    FREYA_STD_FFI_WRITE_BYTE,
    FREYA_STD_FFI_IS_NULL,
    FREYA_STD_FFI_CALLBACK,
    FREYA_STD_FS_EXISTS,
    FREYA_STD_FS_REMOVE,
    FREYA_STD_FS_MKDIR,
    FREYA_STD_FS_READ_DIR,
    FREYA_STD_ENV_SET,
    FREYA_STD_PROCESS_RUN,
    FREYA_STD_CRYPTO_SHA256,
    FREYA_STD_CRYPTO_HMAC_SHA256,
    FREYA_STD_RANDOM_BYTES,
    FREYA_STD_TCP_CONNECT,
    FREYA_STD_TCP_LISTEN,
    FREYA_STD_TCP_ACCEPT,
    FREYA_STD_TCP_READ,
    FREYA_STD_TCP_WRITE,
    FREYA_STD_TCP_CLOSE,
    FREYA_STD_HTTP_GET,
    FREYA_STD_STRING_REVERSE,
    FREYA_STD_STRING_COUNT,
    /* HTTPS client (vm_net.c). Appended after the original ids
       so existing bytecode keeps its std id numbering. */
    FREYA_STD_HTTPS_GET,
    FREYA_STD_HTTPS_GET_CA,
    FREYA_STD_ASYNC_HTTPS_GET,
    FREYA_STD_ASYNC_HTTPS_GET_CA,
    /* Redirect-following, proxy-aware request (vm_http.c).
       Appended for the same bytecode-numbering reason. */
    FREYA_STD_HTTP_REQUEST,
    FREYA_STD_ASYNC_HTTP_REQUEST,
    /* Full-result request: Success((status, headers, body)).
       Appended for the same bytecode-numbering reason. */
    FREYA_STD_HTTP_REQUEST_FULL,
    FREYA_STD_ASYNC_HTTP_REQUEST_FULL,
    /* capacity: unbounded: distinct from a written
       capacity so no user capacity value can spell unbounded.
       Appended for the same bytecode-numbering reason. */
    FREYA_STD_CHANNEL_UNBOUNDED,
    /* Select statement primitives, synthesized by the compiler
       from the statement form; never written as builtin calls.
       Appended for the same bytecode-numbering reason. */
    FREYA_STD_SELECT,
    FREYA_STD_SELECT_ASYNC,
    /* TLS server (std/tls, tls_server.c). Appended after the
       original ids so existing bytecode keeps its std id
       numbering. */
    FREYA_STD_TLS_LISTEN,
    FREYA_STD_TLS_ACCEPT,
    FREYA_STD_TLS_READ,
    FREYA_STD_TLS_WRITE,
    FREYA_STD_TLS_CLOSE,
    /* Listener local port (std/tcp, std/tls): the port a
       listener bound with port 0 was assigned. Appended for
       the same bytecode-numbering reason. */
    FREYA_STD_TCP_LOCAL_PORT,
    FREYA_STD_TLS_LOCAL_PORT,
    /* Child-process Command (std/process). Appended for the
       same bytecode-numbering reason. */
    FREYA_STD_PROCESS_COMMAND,
    FREYA_STD_PROCESS_SPAWN,
    FREYA_STD_PROCESS_WAIT,
    FREYA_STD_PROCESS_KILL,
    FREYA_STD_PROCESS_ID,
    /* Filesystem completion for harness-grade programs:
       byte IO, recursive remove, rename, directory test,
       mkdir -p, and modification times. Appended for the
       same bytecode-numbering reason. */
    FREYA_STD_FS_READ_BYTES,
    FREYA_STD_FS_WRITE_BYTES,
    FREYA_STD_FS_REMOVE_ALL,
    FREYA_STD_FS_RENAME,
    FREYA_STD_FS_IS_DIR,
    FREYA_STD_FS_MKDIR_ALL,
    FREYA_STD_FS_MODIFIED_MS,
    FREYA_STD_FS_SET_MODIFIED_MS,
    /* Platform identity (std/env) and binary stream IO
       (std/tcp, std/tls): strings are UTF-8 text, so a
       binary protocol needs the byte forms, and a program
       that must branch on its platform needs the explicit
       identity instead of probing environment variables
       that only some platforms set. Appended for the same
       bytecode-numbering reason. */
    FREYA_STD_ENV_OS,
    FREYA_STD_ENV_ARCH,
    FREYA_STD_TCP_READ_BYTES,
    FREYA_STD_TCP_WRITE_BYTES,
    FREYA_STD_TLS_READ_BYTES,
    FREYA_STD_TLS_WRITE_BYTES,
    /* Streaming file digest: hashing a large file through
       read_bytes would materialize every byte as an integer. */
    FREYA_STD_CRYPTO_SHA256_FILE,
    /* Native glob matcher behind fs::glob. Appended for the
       same bytecode-numbering reason. */
    FREYA_STD_FS_GLOB_MATCH,
    /* Interactive child pipes (std/process spawn_piped):
       write stdin, read one captured stream with an explicit
       timeout, close stdin. Appended after the glob matcher
       for the same bytecode-numbering reason. */
    FREYA_STD_PROCESS_SPAWN_PIPED,
    FREYA_STD_PROCESS_WRITE_STDIN,
    FREYA_STD_PROCESS_READ_PIPE,
    FREYA_STD_PROCESS_CLOSE_STDIN,
    /* Async TCP (std/tcp connect_async, read_async,
       write_async, read_bytes_async, write_bytes_async,
       accept_async): the same Result contract as the
       synchronous forms, driven by the libuv reactor.
       Appended for the same bytecode-numbering reason. */
    FREYA_STD_ASYNC_TCP_CONNECT,
    FREYA_STD_ASYNC_TCP_READ,
    FREYA_STD_ASYNC_TCP_WRITE,
    FREYA_STD_ASYNC_TCP_READ_BYTES,
    FREYA_STD_ASYNC_TCP_WRITE_BYTES,
    FREYA_STD_ASYNC_TCP_ACCEPT,
    /* Async child processes (std/process output_async,
       status_async, spawn_async, spawn_piped_async,
       wait_async, write_stdin_async, read_stdout_async,
       read_stderr_async): the same Result contract as the
       synchronous forms, driven by uv_spawn and uv_pipe on
       the libuv reactor. Appended for the same
       bytecode-numbering reason. */
    FREYA_STD_ASYNC_PROCESS_COMMAND,
    FREYA_STD_ASYNC_PROCESS_SPAWN,
    FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED,
    FREYA_STD_ASYNC_PROCESS_WAIT,
    FREYA_STD_ASYNC_PROCESS_WRITE_STDIN,
    FREYA_STD_ASYNC_PROCESS_READ_PIPE,
    /* Explicit task ownership (std/asynchronous detach_task,
       detach_group, and the TaskGroup class): detaching a task
       or a group, creating a group, spawning into it, and the
       join future its join method awaits. Appended for the
       same bytecode-numbering reason. */
    FREYA_STD_ASYNC_DETACH_TASK,
    FREYA_STD_ASYNC_DETACH_GROUP,
    FREYA_STD_ASYNC_TASK_GROUP_NEW,
    FREYA_STD_ASYNC_TASK_GROUP_SPAWN,
    FREYA_STD_ASYNC_TASK_GROUP_JOIN
} FreyaStdFn;

/* Core method ids: the checker resolves a method call to one of
   these in FreyaExpr.core_method, the compiler emits it, and the
   VM and JIT dispatch on it. The enum lives with the AST so the
   checker needs no bytecode dependency. */
typedef enum {
    FREYA_CORE_ITER_MAP,
    FREYA_CORE_ITER_FILTER,
    FREYA_CORE_ITER_TAKE,
    FREYA_CORE_ITER_SKIP,
    FREYA_CORE_ITER_ENUMERATE,
    FREYA_CORE_ITER_ZIP,
    FREYA_CORE_ITER_COLLECT,
    FREYA_CORE_ITER_COUNT,
    FREYA_CORE_ITER_SUM_INTEGER,
    FREYA_CORE_ITER_SUM_FLOAT,
    FREYA_CORE_ITER_ANY,
    FREYA_CORE_ITER_ALL,
    FREYA_CORE_ITER_FIND,
    FREYA_CORE_ITER_FOR_EACH,
    FREYA_CORE_ITER_FOLD,
    FREYA_CORE_OPTION_IS_SOME,
    FREYA_CORE_OPTION_IS_NONE,
    FREYA_CORE_OPTION_VALUE_OR,
    FREYA_CORE_OPTION_MAP,
    FREYA_CORE_OPTION_AND_THEN,
    FREYA_CORE_RESULT_IS_SUCCESS,
    FREYA_CORE_RESULT_IS_FAILURE,
    FREYA_CORE_RESULT_VALUE_OR,
    FREYA_CORE_RESULT_MAP,
    FREYA_CORE_RESULT_AND_THEN,
    FREYA_CORE_ARRAY_PUSH,
    FREYA_CORE_ARRAY_POP,
    FREYA_CORE_ARRAY_INSERT,
    FREYA_CORE_ARRAY_REMOVE,
    FREYA_CORE_ARRAY_CONTAINS,
    FREYA_CORE_ARRAY_SORT,
    FREYA_CORE_ARRAY_REVERSE,
    FREYA_CORE_ARRAY_JOIN,
    FREYA_CORE_STRING_SPLIT,
    FREYA_CORE_STRING_TRIM,
    FREYA_CORE_STRING_STARTS_WITH,
    FREYA_CORE_STRING_ENDS_WITH,
    FREYA_CORE_STRING_CONTAINS,
    FREYA_CORE_STRING_REPLACE,
    FREYA_CORE_STRING_UPPER,
    FREYA_CORE_STRING_LOWER,
    FREYA_CORE_STRING_PARSE_INTEGER,
    FREYA_CORE_STRING_PARSE_FLOAT,
    FREYA_CORE_STRING_PARSE_I32,
    FREYA_CORE_STRING_PARSE_U32,
    FREYA_CORE_STRING_PARSE_U64,
    FREYA_CORE_STRING_PARSE_F32,
    FREYA_CORE_WRAPPING_ADD,
    FREYA_CORE_WRAPPING_SUB,
    FREYA_CORE_WRAPPING_MUL,
    FREYA_CORE_STRING_BYTE_LEN,
    FREYA_CORE_STRING_BYTES,
    FREYA_CORE_STRING_BYTE_AT,
    FREYA_CORE_STRING_CHARS,
    FREYA_CORE_MAP_GET,
    FREYA_CORE_MAP_GET_OR,
    FREYA_CORE_MAP_INSERT,
    FREYA_CORE_MAP_REMOVE,
    FREYA_CORE_MAP_CONTAINS,
    FREYA_CORE_MAP_KEYS,
    FREYA_CORE_MAP_VALUES,
    FREYA_CORE_MAP_ENTRIES,
    FREYA_CORE_SET_ADD,
    FREYA_CORE_SET_REMOVE,
    FREYA_CORE_SET_CONTAINS,
    FREYA_CORE_SET_ELEMENTS,
    FREYA_CORE_COLLECTION_IS_EMPTY,
    FREYA_CORE_COLLECTION_CLEAR,
    FREYA_CORE_TASK_CANCEL,
    FREYA_CORE_TASK_IS_DONE,
    FREYA_CORE_FUTURE_IS_DONE,
    FREYA_CORE_CHANNEL_SEND,
    FREYA_CORE_CHANNEL_RECV,
    FREYA_CORE_CHANNEL_TRY_RECV,
    FREYA_CORE_CHANNEL_CLOSE,
    FREYA_CORE_CHANNEL_IS_CLOSED,
    FREYA_CORE_JOIN_HANDLE_JOIN,
    FREYA_CORE_CALLBACK_RELEASE,
    FREYA_CORE_CALLBACK_IS_RELEASED,
    FREYA_CORE_CALLBACK_PTR,
    /* Container form conversion: clone returns the bare
       shallow clone, share returns the SHARED form. The AS
       conversion between the bare and SHARED forms of one
       container type lowers to the same two methods.
       Appended so existing core method ids keep their
       bytecode numbering. */
    FREYA_CORE_CONTAINER_CLONE,
    FREYA_CORE_CONTAINER_SHARE,
    FREYA_CORE_ARRAY_CLEAR
} FreyaCoreMethod;

typedef struct FreyaExpr FreyaExpr;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaExpr *value;
} FreyaFieldInit;

typedef struct FreyaStmt FreyaStmt;

typedef struct FreyaFunction FreyaFunction;
typedef struct {
    const char *name;
    FreyaType *type;
    int is_mutable; /* mutable binding, or rebindable reference */
    int is_reference; /* capture shares the reference cell */
} FreyaCapture;

/* How an anonymous function declares the outer bindings it
   captures. IMPLICIT is the default for lambdas the parser
   synthesizes (defer and using cleanups): they capture what
   they use.
   EXPLICIT is a source anonymous function: every captured
   binding must be named in its [capture ...] list (an absent
   list captures nothing). AUTO is [auto capture]: the explicit
   opt-in to capture every free variable the body uses. */
typedef enum {
    FREYA_CAPTURE_IMPLICIT = 0,
    FREYA_CAPTURE_EXPLICIT,
    FREYA_CAPTURE_AUTO
} FreyaCaptureMode;

/* One name in a source [capture ...] list. */
typedef struct {
    const char *name;
    FreyaSpan span;
    int is_mutable;
    int is_reference;
} FreyaCaptureDecl;

typedef enum {
    FREYA_PATTERN_WILDCARD,
    FREYA_PATTERN_BINDING, /* binds the matched value */
    FREYA_PATTERN_NAME, /* unresolved: variant or binding, by type */
    FREYA_PATTERN_LITERAL, /* integer, float, boolean, or string literal */
    FREYA_PATTERN_RANGE, /* integer range, either end optional */
    FREYA_PATTERN_VARIANT, /* enum variant, optional payload pattern */
    FREYA_PATTERN_STRUCT, /* struct field patterns, optional rest */
    FREYA_PATTERN_TUPLE,
    FREYA_PATTERN_AT /* name @ subpattern */
} FreyaPatternKind;

typedef struct FreyaPattern FreyaPattern;

typedef struct {
    const char *name; /* field name */
    FreyaSpan span;
    FreyaPattern *pattern;
    size_t field_index; /* filled by checker */
} FreyaPatternField;

struct FreyaPattern {
    FreyaPatternKind kind;
    FreyaSpan span;
    const char *name; /* binding, variant, struct, or at name */
    const char *qualifier; /* enum/struct qualifier as written, then
                              the internal qualified name after loading */
    const char *module_alias;
    FreyaTypeKind literal_kind; /* LITERAL */
    int64_t integer_value; /* LITERAL integer */
    uint64_t uint_value; /* LITERAL u64 / literal magnitude */
    double float_value; /* LITERAL float */
    int boolean_value; /* LITERAL boolean */
    const char *text; /* LITERAL string bytes, may contain NUL */
    size_t text_length;
    int has_lo; /* RANGE */
    int has_hi;
    int inclusive; /* RANGE upper bound */
    int64_t lo;
    int64_t hi;
    FreyaPattern *sub; /* VARIANT payload or AT subpattern, or NULL */
    FreyaVec fields; /* FreyaPatternField for STRUCT */
    FreyaVec elems; /* FreyaPattern* for TUPLE */
    int has_rest; /* STRUCT: .. allows unlisted fields */
    size_t variant_index; /* VARIANT, filled by checker */
    FreyaType *type; /* matched type, filled by checker */
    int is_reference; /* BINDING/AT: alias the matched place */
    int is_mutable; /* reference binding may rebind */
    int is_shadow; /* binding shadows a visible outer name */
    int is_captured; /* checker: mutable reference captured */
};

typedef struct {
    FreyaPattern *pattern;
    FreyaExpr *guard; /* optional if guard */
    FreyaSpan span;
    FreyaExpr *value; /* match expression arm */
    FreyaVec body; /* FreyaStmt* for match statement arm */
} FreyaMatchArm;

/* One vtable entry of a dynamic conversion. In concrete mode name is
   the lowered implement function (Receiver.Trait.method) and type_args
   its instantiation arguments. In abstract mode (converting a
   bounded type parameter) name is the method name, trait_name
   the declaring trait, and type_args the declaring trait
   arguments; the monomorphizer resolves the implement for
   those arguments and replaces type_args with its
   instantiation arguments. In dynamic-to-dynamic mode slot is
   the entry index in the source vtable. */
typedef struct {
    const char *name;
    const char *trait_name;
    FreyaVec type_args; /* FreyaType* */
    int slot;
} FreyaDynamicVtableEntry;

/* How a dynamic conversion builds its vtable. */
enum {
    FREYA_DYNAMIC_CONCRETE = 0, /* struct/enum value, function entries */
    FREYA_DYNAMIC_ABSTRACT = 1, /* bounded parameter, resolved by mono */
    FREYA_DYNAMIC_UPCAST = 2,   /* dynamic Sub to dynamic Super, slot entries */
    FREYA_DYNAMIC_ITERATOR = 3  /* Iterator<T> or iterable value converted
                               to dynamic Iterator<T>; the single entry
                               is the Maybe<T> enum index */
};

typedef struct {
    const char *text; /* literal chunk, may contain NUL */
    size_t length;
    /* Format spec of the expression following this chunk:
       {expr:width}, {expr:width.precision}, {expr:.precision}.
       -1 means absent. */
    int format_width;
    int format_precision;
} FreyaInterpPart;

/* One destructuring binding; name NULL discards the element. */
typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *type; /* NULL for a discard, or until the checker
                        fills an omitted annotation */
    int is_captured;
    int annotation_missing; /* no ': type' written */
    int result_used; /* checker: a Result binding was read */
    int is_reference; /* alias the tuple element place */
    int is_mutable; /* reference binding may rebind */
    int is_shadow; /* binding shadows a visible outer name */
} FreyaBinding;

struct FreyaExpr {
    FreyaExprKind kind;
    FreyaSpan span;
    FreyaType *type; /* filled by the checker */
    int64_t integer_value;
    uint64_t uint_value; /* u64 literal, or magnitude for INT64_MIN */
    FreyaTypeKind literal_kind; /* INTEGER/FLOAT expr suffix kind */
    double float_value;
    int boolean_value;
    const char *text; /* string literal, name, field name, struct name */
    const char *module_alias; /* qualifier on calls and constructions */
    FreyaVec type_args; /* FreyaType* for generic calls and literals */
    size_t text_length; /* string literal byte length, may contain NUL */
    FreyaOp op;
    FreyaExpr *left;
    FreyaExpr *right;
    FreyaVec args;   /* FreyaExpr* for calls and array literals */
    FreyaVec fields; /* FreyaFieldInit for constructions */
    FreyaVec arms;   /* FreyaMatchArm for match expressions */
    const char *resolved_name; /* enum/method name after checking */
    size_t variant_index; /* enum variant after checking */
    int inclusive; /* range/slice upper bound */
    int has_start; /* slice */
    int has_end;   /* slice */
    FreyaFunction *lambda; /* lambda expression */
    FreyaVec captures; /* FreyaCapture, filled by checker */
    int core_method; /* builtin method id, -1 when none */
    int is_field_call; /* method-call syntax on a function field */
    FreyaVec arg_names; /* const char* parallel to args, NULL positional */
    int pack_variadic; /* checker: pack trailing args into an array */
    size_t variadic_count; /* trailing args to pack when pack_variadic */
    FreyaType *otherwise_return; /* checker: enclosing return type,
                                    NULL at a void boundary */
    int otherwise_is_result; /* checker: operand is Result, not Maybe */
    int otherwise_absent;    /* parser: 'otherwise absent' was written */
    int otherwise_boundary;  /* checker: void function, Failure/None
                                is a runtime error here */
    FreyaStdFn std_id; /* CALL: core stdlib function, or NONE */
    const char *trait_name; /* checker: trait dispatch (method call,
                               binary/unary operator overload, or
                               iterator adapter next); resolved_name
                               is NULL while the receiver is abstract */
    FreyaVec interp_parts; /* FreyaInterpPart, args.count + 1 entries */
    FreyaVec dynamic_vtable; /* FreyaDynamicVtableEntry, DYNAMIC_COERCE only */
    int dynamic_mode;        /* FREYA_DYNAMIC_* for DYNAMIC_COERCE */
    int is_constructor_construction; /* class constructor prologue:
                                   omitted fields take their field
                                   initializer, or an internal
                                   placeholder the definite
                                   assignment check proves is
                                   assigned before any read or
                                   exit */
    int construction_has_positional; /* checker: field construction
                                   supplied a positional argument,
                                   so no field may be omitted */
    int construction_omits_fields; /* checker: field construction
                                   omits at least one field with
                                   an initializer, which the
                                   compiler evaluates */
    FreyaType *reflect_type; /* reflect.from_json<T>: the T */
    FreyaType *convert_type; /* CONVERT: the AS target type; an abstract convert
                           method call records its target here too */
    const char *convert_method; /* CONVERT: lowered Convert method
                                   name for a custom conversion,
                                   NULL for a primitive conversion */
    int bare_builtin_variant; /* parser: Some/None/Success/
                                 Failure written bare, not
                                 qualified Maybe::Some; a SHADOW
                                 binding of that name wins */
    int qualified_call; /* parser: A::B(...) carried call parens;
                           the loader uses it to tell a module
                           function call from a bare module
                           function or constant reference */
    const FreyaFunction *callee_function; /* checker: resolved
        function or method for a call, for annotation use-site
        diagnostics (deprecated, must_use); NULL otherwise */
    int is_new_expr; /* parser: new Type(...) constructor syntax
                        (text is "new", resolved_name the type);
                        a Type::new(...) node without it is the
                        removed spelling and is diagnosed */
    /* Reference modes, set by the checker. is_reference_context:
       compile to the place cell, not a copy. reference_wrap:
       a temporary or unpromotable value wraps in a fresh cell
       (reference field construction and rebind only).
       is_reference_result: a call returning reference; value
       context dereferences it. identity_equality: == or !=
       comparing place identity. receiver_is_reference: a
       method/property/core receiver or a FOR iterable
       through a reference field, or reference self,
       compiled via a hidden cell local. receiver_is_place:
       a mutable-self receiver or a FOR place iterator
       naming a mutable place (a mutable field, tuple
       element, array element, or map entry), compiled by
       snapshotting the place into a hidden local and
       storing the mutated receiver back into the place;
       a FOR loop reloads before each next call and stores
       after it. */
    int is_reference_context;
    int reference_wrap;
    int is_reference_result;
    int identity_equality;
    int receiver_is_reference;
    int receiver_is_reference_self;
    int receiver_is_place;
};

typedef enum {
    FREYA_ITERABLE_NONE,
    FREYA_ITERABLE_ARRAY,
    FREYA_ITERABLE_STRING,
    FREYA_ITERABLE_RANGE,
    FREYA_ITERABLE_USER,
    FREYA_ITERABLE_ADAPTER,
    FREYA_ITERABLE_DYNAMIC /* dynamic Iterator<T>: next through the vtable */
} FreyaIterableKind;

typedef enum {
    FREYA_STMT_VARIABLE,
    FREYA_STMT_ASSIGN,
    FREYA_STMT_EXPR,
    FREYA_STMT_IF,
    FREYA_STMT_WHILE,
    FREYA_STMT_FOR,
    FREYA_STMT_BREAK,
    FREYA_STMT_CONTINUE,
    FREYA_STMT_RETURN,
    FREYA_STMT_MATCH,
    FREYA_STMT_YIELD,
    FREYA_STMT_DEFER, /* expr: synthesized cleanup lambda */
    FREYA_STMT_USING, /* name/declared/expr + body; target: close lambda */
    FREYA_STMT_SELECT, /* select_arms */
    FREYA_STMT_DO_NOTHING /* the explicit empty-body statement */
} FreyaStmtKind;

typedef struct {
    FreyaExpr *condition; /* NULL for the else branch */
    FreyaVec body;        /* FreyaStmt* */
} FreyaBranch;

/* One select case. RECV and SEND carry a channel expression;
   SEND also carries the value expression, AFTER carries the
   millisecond duration expression in value, and DEFAULT
   carries neither. Binding is the optional result name (NULL
   discards): Maybe<T> for RECV, boolean for SEND. */
typedef enum {
    FREYA_SELECT_RECV,
    FREYA_SELECT_SEND,
    FREYA_SELECT_AFTER,
    FREYA_SELECT_DEFAULT
} FreyaSelectKind;

typedef struct {
    FreyaSelectKind kind;
    FreyaSpan span;
    const char *binding;
    FreyaSpan binding_span;
    FreyaType *binding_type; /* filled by the checker */
    int binding_is_captured;
    int binding_is_mutable;
    int binding_is_reference;
    int binding_is_shadow; /* binding shadows an outer name */
    FreyaExpr *channel;
    FreyaExpr *value;
    FreyaVec body; /* FreyaStmt* */
} FreyaSelectArm;

struct FreyaStmt {
    FreyaStmtKind kind;
    FreyaSpan span;
    const char *name;     /* variable/for/using variable name */
    FreyaSpan name_span;  /* span of name, for diagnostics */
    FreyaType *declared;  /* variable/for/using annotation; NULL until
                             the checker fills an omitted one */
    int is_mutable;       /* mutable variable / mutable variable for target;
                             plain variable is immutable. With
                             is_reference, mutable governs rebinding
                             only; mutation through the alias is
                             always allowed. */
    int is_reference;     /* reference variable / for reference */
    int is_shadow;        /* binding shadows a visible outer name */
    int is_rebind;        /* checker: assignment rebinds a mutable
                             reference binding or field */
    int annotation_missing; /* no ': type' written */
    FreyaExpr *expr;      /* initializer, condition, value, return value */
    FreyaExpr *target;    /* assignment target */
    FreyaExpr *range_end; /* for loop upper bound */
    FreyaVec branches;    /* FreyaBranch for if */
    FreyaVec body;        /* FreyaStmt* for while/for */
    FreyaVec arms;        /* FreyaMatchArm for match */
    FreyaVec select_arms; /* FreyaSelectArm for select */
    FreyaVec type_args;   /* iterator method type arguments */
    FreyaOp op;           /* compound assignment operator */
    int is_compound;
    int iterable_kind;    /* FreyaIterableKind, filled by checker */
    int is_captured;      /* mutable variable captured by a lambda:
                             cell storage */
    int result_used;      /* checker: a Result variable was read */
    const char *resolved_name; /* iterator next function, or trait
                                  operator function for compound assign */
    const char *trait_name; /* checker: trait dispatch pending or done */
    FreyaVec bindings; /* FreyaBinding for destructuring variable */
    size_t dynamic_slot;   /* vtable slot of next for a dynamic iterator */
};

/* Annotations: compile-time metadata written @name or
   @name(args) before a declaration, or grouped in one
   @annotations[ ... ] block. Arguments are constants only
   (string, integer, float, boolean, or a bare name for an enum-like
   value) and may be named; an annotation never runs code.
   Builtins (deprecated, must_use, inline, noinline) are
   enforced by the checker, the JIT, and the JIT.
   Custom annotations are declared with an annotation
   declaration carrying explicit targets, retention (source:
   compiler and LSP only; runtime: also in the reflection
   registry), and repeatability. */
typedef enum {
    FREYA_ANNOTATION_CONST_STRING,
    FREYA_ANNOTATION_CONST_INTEGER,
    FREYA_ANNOTATION_CONST_FLOAT,
    FREYA_ANNOTATION_CONST_BOOLEAN,
    FREYA_ANNOTATION_CONST_NAME /* bare identifier value */
} FreyaAnnotationConstKind;

typedef struct {
    const char *name; /* named argument name, or NULL positional */
    FreyaSpan span;
    FreyaAnnotationConstKind kind;
    const char *text; /* string bytes or name text */
    size_t text_length;
    int64_t integer_value;
    double float_value;
    int boolean_value;
} FreyaAnnotationArg;

typedef struct {
    const char *name; /* as written, segments joined by "::" */
    const char *resolved_name; /* loader: internal qualified name
                                  for a custom annotation, else
                                  NULL (builtin or unknown) */
    FreyaSpan span;
    FreyaVec args; /* FreyaAnnotationArg */
} FreyaAnnotation;

/* Declaration kinds an annotation may target. */
enum {
    FREYA_ANNOTATION_TARGET_FUNCTION = 1 << 0,
    FREYA_ANNOTATION_TARGET_METHOD = 1 << 1,
    FREYA_ANNOTATION_TARGET_TYPE = 1 << 2, /* struct/class/enum/trait/alias */
    FREYA_ANNOTATION_TARGET_FIELD = 1 << 3,
    FREYA_ANNOTATION_TARGET_PARAMETER = 1 << 4,
    FREYA_ANNOTATION_TARGET_VARIANT = 1 << 5,
    FREYA_ANNOTATION_TARGET_CONSTANT = 1 << 6
};

typedef struct {
    const char *name;
    FreyaSpan span;
    const char *type_name; /* string, integer, float, boolean, or name */
    int has_default;
    FreyaAnnotationArg default_value;
    int is_mutable;
    int is_reference;
} FreyaAnnotationParam;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file; /* defining module path, for diagnostics */
    int targets;      /* FREYA_ANNOTATION_TARGET_* bitmask */
    int retention_runtime; /* 0 source, 1 runtime */
    int repeatable;
    FreyaVec params; /* FreyaAnnotationParam */
} FreyaAnnotationDecl;

/* First annotation in the list whose written or resolved name
   equals name, or NULL. */
const FreyaAnnotation *freya_annotation_find(const FreyaVec *annotations,
                                             const char *name);
/* Named argument of an annotation, or NULL. */
const FreyaAnnotationArg *freya_annotation_arg(
    const FreyaAnnotation *annotation, const char *name);
/* String argument value (named, else positional index), or NULL. */
/* 1 for inline(), -1 for noinline(), 0 for neither. */
int freya_annotation_inline_hint(const FreyaVec *annotations);
const char *freya_annotation_string_arg(
    const FreyaAnnotation *annotation, const char *name,
    size_t positional);

/* Declared memory layout of a structure, from the builtin
   REPRESENTATION(...) annotation. NONE is an
   ordinary structure with no foreign layout guarantee; such
   a structure cannot cross a FOREIGN boundary. C is the C
   field order, alignment, padding, and size. PACKED is
   sequential fields with alignment 1 and no padding.
   TRANSPARENT is exactly one field whose representation and
   ABI the structure shares. */
typedef enum {
    FREYA_REPR_NONE,
    FREYA_REPR_C,
    FREYA_REPR_PACKED,
    FREYA_REPR_TRANSPARENT
} FreyaRepresentation;

/* Layout named by a REPRESENTATION annotation in the list,
   or FREYA_REPR_NONE when there is none or its layout value
   is not C, PACKED, or TRANSPARENT. The checker diagnoses
   duplicate, conflicting, and unknown representations; this
   lookup only stamps the declaration for later phases. */
FreyaRepresentation freya_representation_from_annotations(
    const FreyaVec *annotations);

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *type; /* element type when is_variadic; local is type[] */
    int is_mutable; /* mutable variable parameter (mutable variable
                       self); with is_reference, the alias may
                       rebind locally */
    int is_reference; /* reference parameter or reference self */
    int is_shadow; /* parameter shadows a visible outer name */
    int annotation_missing; /* no ': type' written */
    int is_captured;
    FreyaExpr *default_value; /* literal default, or NULL */
    int is_variadic; /* last parameter, collects trailing arguments */
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaParam;

/* One trait bound on a type parameter: T: Show, T: Iterator<integer>.
   trait_name is the internal qualified name after loading. */
typedef struct {
    const char *trait_name;
    const char *module_alias; /* qualifier before module resolution */
    FreyaVec type_args;       /* FreyaType* */
    FreyaSpan span;
} FreyaBound;

/* One bound expression from a where clause: a trait bound
   (T: Show), a closed-set member type (T: integer or string),
   or an and/or combination. Mixing and with or requires
   explicit parentheses, as in (Show and Eq) or Clone. */
typedef enum {
    FREYA_BOUND_EXPR_TRAIT,
    FREYA_BOUND_EXPR_TYPE,
    FREYA_BOUND_EXPR_AND,
    FREYA_BOUND_EXPR_OR
} FreyaBoundExprKind;

typedef struct FreyaBoundExpr {
    FreyaBoundExprKind kind;
    FreyaSpan span;
    FreyaBound bound;   /* TRAIT */
    FreyaType *type;    /* TYPE: the closed-set member */
    struct FreyaBoundExpr *left;  /* AND / OR */
    struct FreyaBoundExpr *right; /* AND / OR */
} FreyaBoundExpr;

typedef struct {
    const char *name;
    FreyaSpan span;
    /* The trait bounds every alternative guarantees: the
       intersection over or branches of the and leaves. The
       checker uses these for capability inside the body;
       bound_expr is the full written constraint checked at
       each instantiation. bound_expr is NULL only on
       synthetic builtin parameters. */
    FreyaVec bounds; /* FreyaBound */
    FreyaBoundExpr *bound_expr;
} FreyaTypeParam;

struct FreyaFunction {
    const char *name;
    FreyaSpan span;
    int is_pub; /* visibility tier: 0 private, 1 public,
                   2 export */
    const char *file; /* defining module path, for diagnostics */
    const char *package_root; /* defining package, stamped
                                 by the loader */
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec params; /* FreyaParam */
    FreyaVec captures; /* FreyaCapture for lambdas */
    FreyaCaptureMode capture_mode; /* anonymous functions */
    FreyaVec declared_captures; /* FreyaCaptureDecl, source list */
    FreyaSpan capture_list_span; /* the [capture ...] list, if any */
    FreyaType *return_type;
    int return_is_reference; /* returns reference T: caller may alias
                                the returned place */
    int return_annotation_missing; /* no
                                      'returns type' written */
    int body_checked; /* checker: body already checked */
    FreyaVec body; /* FreyaStmt* */
    int is_method; /* lowered implement method: self writes back */
    int is_lambda;
    int is_generator; /* generator function/lambda: yield, Iterator<T> */
    int is_async; /* async function/lambda: await, Future<T> */
    /* FFI declaration: unsafe foreign function with no body.
       foreign_library is the dlopen name ("c" for the process
       C library) and foreign_symbol the C symbol. */
    int is_foreign;
    int is_foreign_variadic; /* foreign declaration ends in ... */
    const char *foreign_library;
    const char *foreign_symbol;
    /* Native function: declared in source with native function, or
       synthesized for a native registered through the embedding
       API. native_name is the registration name, preserved when
       the loader qualifies name with its module; native_index
       selects the registered native callback, and is
       (size_t)-1 in a source declaration until the checker
       assigns an index no synthesized declaration uses. */
    int is_native;
    const char *native_name;
    size_t native_index;
    int has_body; /* 0 for a trait method signature without a default */
    /* Native testing: a test block, or the per-file setup/teardown
       block, lowered to a void function with an internal name that
       no source identifier can spell. test_name is the display name
       from test "...":; test_skip marks test "..." skip:. */
    int is_test;
    int is_comment_example; /* EXAMPLE section body: checked
                               on every build; executed only
                               by the example runner when an
                               OUTPUT section is present */
    const char *comment_output; /* expected stdout of the
                                   example, or NULL */
    int test_skip;
    const char *test_name;
    int is_setup;
    int is_teardown;
    /* Class sugar: a method declared in a class body. is_pub is
       then member visibility (private by default); methods in a
       separate implement block are not class members and gain no
       private access. A constructor is a static method named
       new; a property setter is named $set$<property>. */
    int is_class_member;
    int is_static;
    int is_constructor;
    int is_property;
    int is_property_setter;
    int in_entry_module; /* stamped by the loader on merged functions */
    /* Declared unsafe: every call site must be inside an unsafe
       expression, and the function cannot be used as a value.
       The body is not implicitly unsafe. */
    int is_unsafe;
    /* Stamped by the loader when the defining module was loaded
       through a std::<name> import. Only such functions may call
       the hidden std.* primitives. */
    int in_stdlib_module;
    /* Explicit overloading: declared with the overload marker.
       overload_name is the source (qualified) name shared by
       every member of the set; the checker rewrites name to
       the internal mangled name (source name plus parameter
       types) once the set is validated, so every later phase
       resolves a member by its unique internal name exactly
       as it resolves a plain function. module_name is the
       defining module qualifier stamped by the loader (NULL
       in a single-module program): an overload set is
       declared in one module and no other module extends
       it. */
    int is_overload;
    const char *overload_name;
    const char *module_name;
    FreyaVec annotations; /* FreyaAnnotation */
};

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *type;
    int is_pub; /* struct fields are public; class fields are
                   private unless declared public */
    int is_reference; /* field slot holds a shared reference cell */
    int is_mutable; /* mutable field may be assigned after
                       construction; with is_reference, the field
                       may also rebind to another cell */
    FreyaExpr *initializer; /* field initializer expression, or
                               NULL: evaluated fresh for every
                               construction that omits the field
                               (named field construction) and
                               before every constructor body, in
                               field declaration order. It is
                               checked in the declaring module
                               and type-parameter scope, with no
                               SELF and no constructor
                               parameters in scope. */
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaStructField;

typedef struct FreyaStructDecl {
    const char *name;
    FreyaSpan span;
    int is_pub; /* visibility tier: 0 private, 1 public,
                   2 export */
    const char *file; /* defining module path, for diagnostics */
    const char *package_root; /* defining package, stamped
                                 by the loader */
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec fields; /* FreyaStructField */
    int is_builtin; /* synthetic Pair declaration */
    FreyaRepresentation representation; /* REPRESENTATION
                      layout declared on the structure */
    int is_class; /* declared with class: struct plus member
                     visibility, constructor, static methods,
                     and properties; values are struct values */
    const char *module_name; /* defining module qualifier stamped
                                by the loader, as on
                                FreyaFunction: the scope a field
                                initializer is checked in */
    int in_stdlib_module; /* stamped by the loader when the
                             defining module was loaded through
                             a std::<name> import */
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaStructDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaType *payload; /* NULL for a unit variant */
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaEnumVariant;

typedef struct FreyaEnumDecl {
    const char *name;
    FreyaSpan span;
    int is_pub;
    int is_builtin; /* synthetic Maybe declaration */
    const char *file;
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec variants;    /* FreyaEnumVariant */
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaEnumDecl;

typedef struct {
    FreyaType *receiver;
    FreyaSpan span;
    const char *file;
    const char *package_root; /* defining package, stamped
                                 by the loader */
    FreyaVec type_params; /* FreyaTypeParam */
    FreyaVec methods;     /* FreyaFunction */
    const char *trait_name; /* NULL for an inherent implement */
    const char *trait_module_alias;
    FreyaVec trait_args; /* FreyaType* for implement Iterator<integer> for T */
    int is_class_body; /* inherent implement desugared from a class body;
                          only its methods see private members */
} FreyaImplementDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    int is_builtin; /* synthetic Add/Eq/Iterator/... declaration */
    const char *file;
    FreyaVec type_params; /* FreyaTypeParam */
    /* Supertraits as written: trait Named: Show + Eq. A bound on
       this trait implies each supertrait, and an implement of this
       trait requires an implement of each supertrait for the same
       receiver. */
    FreyaVec supertraits; /* FreyaBound */
    FreyaVec methods;     /* FreyaFunction; has_body = default method */
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaTraitDecl;

typedef struct {
    /* One item of a FROM ... IMPORT declaration, as parsed:
       path is the crate-qualified parent the item is named
       from (std, std::build, core::net), item_name the name
       written after IMPORT, and alias the name it binds in
       this module (the AS alias, or item_name itself). The
       loader resolves the item: a submodule path::item_name
       binds the whole module under alias (winning over a
       same-named declaration of the parent, which stays
       reachable through the whole parent module), and any
       other item binds a declaration of the module path
       through the matching FreyaUse. After resolution path
       is the module actually loaded (path::item_name for a
       whole-module binding, path itself behind a declaration
       binding) and from_path keeps the written parent.
       Resolution goes through the module tree declared in
       build.frey, or the builtin std crate, never relative
       to the importing file. Empty when the declaration was
       malformed and the parser already recorded the
       diagnostic. */
    const char *path;
    const char *crate_name;
    const char *alias;
    const char *item_name;
    const char *from_path;
    /* Visibility written before FROM: 0 private (also the
       bare form), 1 PUBLIC, 2 EXPORT. It re-exports a
       declaration item; a whole-module item may not carry
       it, because a module binding is never re-exported. */
    int is_pub;
    FreyaSpan span;         /* the item name */
    FreyaSpan name_span;    /* the item name */
    FreyaSpan alias_span;   /* the AS alias, or the item name */
    FreyaSpan statement_span; /* the FROM keyword */
    FreyaSpan parent_span;    /* the written parent path */
    /* Synthetic import behind a declaration binding: its
       alias no source identifier can spell, so binding one
       declaration never binds the module name beside it. */
    int is_synthetic;
    /* The file that wrote the import, stamped by the loader.
       The same import in two files of one multi-file module
       binds once; written twice in one file it is an error.
       NULL until the loader stamps it. */
    const char *file;
} FreyaImport;

typedef struct {
    const char *name;
    FreyaSpan span;
    int is_pub;
    const char *file;
    FreyaType *type;
    FreyaVec annotations; /* FreyaAnnotation */
} FreyaAliasDecl;

typedef struct {
    const char *name;
    FreyaSpan span;
    FreyaSpan name_span;
    int is_pub;
    const char *file;
    FreyaType *type; /* NULL until checker fills an omitted one */
    int annotation_missing;
    int is_mutable;
    int is_reference;
    FreyaExpr *value;
    FreyaVec annotations; /* FreyaAnnotation */
    /* Defining module qualifier stamped by the loader, as on
       FreyaFunction: NULL in a single-module program, "" in
       the entry module, the internal name prefix in an
       imported module. The merged name is the qualifier and
       the written name joined by a dot, or the written name
       alone when the qualifier is empty. */
    const char *module_name;
} FreyaConstantDecl;

typedef struct {
    const char *module_alias;
    const char *name;    /* declaration name in the target module */
    const char *as_name; /* name bound in this module */
    FreyaSpan span;      /* the item name */
    FreyaSpan alias_span; /* the AS alias, or the item name */
    int is_pub; /* PUBLIC/EXPORT re-exports; private binds locally */
    /* Pending until the loader resolves the FROM ... IMPORT
       item this binding was parsed from: the item may name a
       submodule instead of a declaration, in which case the
       loader clears the binding (name and as_name NULL) and
       the matching FreyaImport binds the whole module. */
    int is_pending;
    /* The crate-qualified parent path of the FROM ... IMPORT
       item (FROM std::build IMPORT Builder). The target
       module loads through a synthetic import; this path is
       what diagnostics name. */
    const char *from_path;
    /* The file that wrote the binding, stamped by the loader
       as on FreyaImport. NULL until the loader stamps it. */
    const char *file;
} FreyaUse;

/* One resolved FROM ... IMPORT binding of a value name (a
   function or a constant) in the merged program, stamped by
   the loader: the bound name is visible bare in every
   function of the module named by module_name (the defining
   qualifier, "" for the entry module), so a scoped binding
   of the same name shadows it and the SHADOW rule governs
   the binding. Type and annotation bindings are not
   stamped: those names live outside the value namespace a
   scoped binding shadows. */
typedef struct {
    const char *name; /* bound name, as written after AS */
    FreyaSpan span;
    const char *module_name;
    const char *file;
} FreyaModuleBinding;

/* One structured COMMENT block before a declaration: a
   top-level declaration, or a member declaration (a
   structure or class field, a class, trait, or implement
   method, a property, a constructor, or an enumeration
   variant). Sections are the raw text between their
   header and END lines, or NULL when the section is
   absent. decl_offset is the byte offset of the
   declaration the block documents. decl_name names a
   documented member as container.member (Point.x,
   Counter.CONSTRUCTOR, Shape.Circle) and is NULL for a
   top-level declaration, whose name the parser resolves
   from decl_offset. The EXAMPLE section is also parsed
   into a synthetic is_comment_example function, so it is
   syntax- and type-checked in module scope. With an
   OUTPUT section the example is also a test: the example
   runner executes it and compares its stdout exactly
   with the OUTPUT text, each line terminated by a
   newline. The OUTPUT WITHOUT TRAILING NEWLINE section
   form compares exactly with no final newline instead,
   and sets output_without_trailing_newline. */
typedef struct {
    FreyaSpan span;
    size_t decl_offset;
    const char *decl_name;
    const char *description;
    const char *example;
    const char *output;
    int output_without_trailing_newline;
    const char *returns;
    const char *file;
} FreyaDocComment;

typedef struct {
    FreyaVec imports;   /* FreyaImport */
    FreyaVec uses;      /* FreyaUse */
    FreyaVec functions; /* FreyaFunction */
    FreyaVec structs;   /* FreyaStructDecl */
    FreyaVec enums;     /* FreyaEnumDecl */
    FreyaVec implement_blocks;     /* FreyaImplementDecl */
    FreyaVec traits;    /* FreyaTraitDecl */
    FreyaVec aliases;   /* FreyaAliasDecl */
    FreyaVec constants; /* FreyaConstantDecl */
    FreyaVec annotation_decls; /* FreyaAnnotationDecl */
    /* Resolved value bindings from FROM ... IMPORT, stamped by
       the loader on the merged program; empty in a parsed
       single-module program. */
    FreyaVec module_bindings; /* FreyaModuleBinding */
    FreyaVec docs; /* FreyaDocComment, in source order */
} FreyaProgram;

#ifdef __cplusplus
}
#endif

#endif
