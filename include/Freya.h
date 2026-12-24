#ifndef FREYA_H
#define FREYA_H

/* Public embedding API.
 *
 * A host program creates a VM, registers native functions,
 * loads Freya source, and calls Freya functions by name.
 * Every failure is a status value plus a message from
 * freya_embed_last_error; the embedding layer never exits the
 * process on a Freya error. The one exception is allocation
 * failure outside the memory cap, which is fatal exactly as in
 * the CLI.
 *
 * Sandbox: FreyaEmbedConfig carries an explicit capability
 * mask (file, environment, exit, FFI, threads, stdin), an
 * instruction budget, and a memory cap. A capability the mask
 * omits makes the corresponding std operation a runtime error
 * at its call site. The instruction budget counts bytecode
 * instructions and disables the JIT for the run, so native
 * loops cannot bypass it. The memory cap bounds accounted live
 * heap bytes; exceeding it unwinds the call, releases its
 * heap, and leaves the VM usable for the next call. Budget
 * and capability failures are ordinary runtime errors.
 *
 * Threading: a VM is used from one thread at a time. Freya
 * threads spawned inside a program run on their own heaps;
 * see the guide. Distinct VMs on distinct threads are
 * independent.
 *
 * Values crossing the boundary are trees: void, int, float,
 * bool, string, array, map, struct, tuple, enum (including
 * Option and Result), set, range, and ptr. Constructors
 * allocate an owned tree; release it with
 * freya_embed_value_free. Arguments are borrowed for the
 * call, so the caller frees its own tree afterwards. Results
 * are owned by the caller and freed the same way. A native
 * callback receives borrowed arguments and transfers ownership
 * of its result tree to the VM.
 *
 * This header is the entire public C API, like Python.h: the
 * headers under include/freya/ in the source tree are internal
 * implementation headers, are not installed, and may change
 * without notice. Only the declarations below are supported
 * for embedders.
 *
 * Versioning: Freya follows semantic versioning. Before 1.0,
 * minor releases may break this API; patch releases do not.
 * From 1.0, breaking changes require a major release. The
 * FREYA_VERSION_* macros name the header version;
 * freya_embed_version reports the library version, and the
 * two must agree in major and minor for a supported pairing.
 * Struct layouts in this header are part of the API for the
 * release that defines them; new fields are added only in a
 * release that may break the API under the rule above. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FREYA_VERSION_MAJOR 0
#define FREYA_VERSION_MINOR 2
#define FREYA_VERSION_PATCH 0

/* Export annotation for the public API. Internal symbols are
   not annotated and stay hidden in a shared-library build;
   FREYA_STATIC_DEFINE silences the annotation for static
   linking, and FREYA_BUILDING_LIBRARY marks the library's
   own translation units. */
#if defined(FREYA_STATIC_DEFINE)
#define FREYA_API
#elif defined(_WIN32)
#if defined(FREYA_BUILDING_LIBRARY)
#define FREYA_API __declspec(dllexport)
#else
#define FREYA_API __declspec(dllimport)
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define FREYA_API __attribute__((visibility("default")))
#else
#define FREYA_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FreyaEmbedVm FreyaEmbedVm;

typedef enum {
    FREYA_EMBED_OK = 0,
    FREYA_EMBED_ERROR = 1,  /* see freya_embed_last_error */
    FREYA_EMBED_EXITED = 2  /* exit; see exit code out */
} FreyaEmbedStatus;

typedef enum {
    FREYA_EMBED_VOID = 0,
    FREYA_EMBED_INT,
    FREYA_EMBED_FLOAT,
    FREYA_EMBED_BOOL,
    FREYA_EMBED_STRING,
    FREYA_EMBED_ARRAY,
    FREYA_EMBED_MAP,
    FREYA_EMBED_STRUCT,
    FREYA_EMBED_TUPLE,
    /* type_name is the enum type, string_value the variant
       name, and items holds the one payload value, or count
       is 0 for a variant without a payload. */
    FREYA_EMBED_ENUM,
    /* items holds the elements, in insertion order. */
    FREYA_EMBED_SET,
    /* int_value is the start, items[0] is an int end, count
       is 1, and bool_value is the inclusive flag. */
    FREYA_EMBED_RANGE,
    /* int_value holds the address bits. */
    FREYA_EMBED_PTR
} FreyaEmbedKind;

typedef struct FreyaEmbedValue FreyaEmbedValue;
struct FreyaEmbedValue {
    FreyaEmbedKind kind;
    int64_t int_value;
    double float_value;
    int bool_value;
    const char *string_value; /* owned copy in a constructed
                                 tree; borrowed in callback args */
    FreyaEmbedValue *items;   /* array/tuple elements, struct
                                 fields, map values */
    FreyaEmbedValue *keys;    /* map keys, parallel to items */
    const char **field_names; /* struct field names */
    const char *type_name;    /* struct or enum type name */
    size_t count;
};

static inline FreyaEmbedValue freya_embed_void(void) {
    FreyaEmbedValue value;
    value.kind = FREYA_EMBED_VOID;
    value.int_value = 0;
    value.float_value = 0;
    value.bool_value = 0;
    value.string_value = NULL;
    value.items = NULL;
    value.keys = NULL;
    value.field_names = NULL;
    value.type_name = NULL;
    value.count = 0;
    return value;
}

static inline FreyaEmbedValue freya_embed_int(int64_t number) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_INT;
    value.int_value = number;
    return value;
}

static inline FreyaEmbedValue freya_embed_float(double number) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_FLOAT;
    value.float_value = number;
    return value;
}

static inline FreyaEmbedValue freya_embed_bool(int boolean) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_BOOL;
    value.bool_value = boolean != 0;
    return value;
}

static inline char *freya_embed_duplicate(const char *text) {
    size_t length = strlen(text == NULL ? "" : text) + 1;
    char *copy = (char *)malloc(length);
    if (copy != NULL) {
        memcpy(copy, text == NULL ? "" : text, length);
    }
    return copy;
}

static inline FreyaEmbedValue freya_embed_string(const char *text) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_STRING;
    value.string_value = freya_embed_duplicate(text);
    return value;
}

static inline FreyaEmbedValue freya_embed_array(
    FreyaEmbedValue *items, size_t count) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_ARRAY;
    value.items = items;
    value.count = count;
    return value;
}

static inline FreyaEmbedValue freya_embed_tuple(
    FreyaEmbedValue *items, size_t count) {
    FreyaEmbedValue value = freya_embed_array(items, count);
    value.kind = FREYA_EMBED_TUPLE;
    return value;
}

static inline FreyaEmbedValue freya_embed_map(
    FreyaEmbedValue *keys, FreyaEmbedValue *values, size_t count) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_MAP;
    value.keys = keys;
    value.items = values;
    value.count = count;
    return value;
}

static inline FreyaEmbedValue freya_embed_struct(
    const char *type_name, const char **field_names,
    FreyaEmbedValue *fields, size_t count) {
    FreyaEmbedValue value = freya_embed_void();
    size_t i;
    value.kind = FREYA_EMBED_STRUCT;
    value.type_name = freya_embed_duplicate(type_name);
    value.items = fields;
    value.count = count;
    if (field_names != NULL && count > 0) {
        value.field_names =
            (const char **)malloc(count * sizeof *value.field_names);
        if (value.field_names != NULL) {
            for (i = 0; i < count; i++) {
                value.field_names[i] =
                    freya_embed_duplicate(field_names[i]);
            }
        }
    }
    return value;
}

/* An enum value: payload is transferred into the tree, or
   NULL for a variant without a payload. The type and variant
   names are copied. */
static inline FreyaEmbedValue freya_embed_enum(
    const char *type_name, const char *variant_name,
    FreyaEmbedValue *payload) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_ENUM;
    value.type_name = freya_embed_duplicate(type_name);
    value.string_value = freya_embed_duplicate(variant_name);
    if (payload != NULL) {
        value.items = (FreyaEmbedValue *)malloc(
            sizeof *value.items);
        if (value.items != NULL) {
            value.items[0] = *payload;
            value.count = 1;
        }
    }
    return value;
}

static inline FreyaEmbedValue freya_embed_set(
    FreyaEmbedValue *items, size_t count) {
    FreyaEmbedValue value = freya_embed_array(items, count);
    value.kind = FREYA_EMBED_SET;
    return value;
}

static inline FreyaEmbedValue freya_embed_range(
    int64_t start, int64_t end, int inclusive) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_RANGE;
    value.int_value = start;
    value.bool_value = inclusive != 0;
    value.items =
        (FreyaEmbedValue *)malloc(sizeof *value.items);
    if (value.items != NULL) {
        value.items[0] = freya_embed_int(end);
        value.count = 1;
    }
    return value;
}

static inline FreyaEmbedValue freya_embed_ptr(void *pointer) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_PTR;
    value.int_value = (int64_t)(uintptr_t)pointer;
    return value;
}

/* Releases an owned value tree. Safe on a void value and on
   a tree whose children were transferred away only when the
   caller first detached them. */
static inline void freya_embed_value_free(FreyaEmbedValue *value) {
    size_t i;
    if (value == NULL) {
        return;
    }
    free((void *)value->string_value);
    free((void *)value->type_name);
    for (i = 0; i < value->count; i++) {
        if (value->items != NULL) {
            freya_embed_value_free(&value->items[i]);
        }
        if (value->keys != NULL) {
            freya_embed_value_free(&value->keys[i]);
        }
        if (value->field_names != NULL) {
            free((void *)value->field_names[i]);
        }
    }
    free(value->items);
    free(value->keys);
    free((void *)value->field_names);
    *value = freya_embed_void();
}

/* Capability bits for FreyaEmbedConfig.capabilities. */
enum {
    FREYA_EMBED_CAP_FILE = 1u << 0,
    FREYA_EMBED_CAP_ENV = 1u << 1,
    FREYA_EMBED_CAP_EXIT = 1u << 2,
    FREYA_EMBED_CAP_FFI = 1u << 3,
    FREYA_EMBED_CAP_THREAD = 1u << 4,
    FREYA_EMBED_CAP_STDIN = 1u << 5,
    FREYA_EMBED_CAP_NET = 1u << 6,
    FREYA_EMBED_CAP_ALL = (1u << 7) - 1
};

typedef struct {
    /* Explicit capability mask; 0 grants nothing. Passing a
       NULL config to freya_embed_create grants everything with
       no limits, like the CLI. */
    unsigned capabilities;
    size_t instruction_budget; /* 0 = unlimited */
    size_t memory_cap;         /* bytes, 0 = unlimited */
    int jit_enabled;
    FILE *output; /* print destination, NULL = stdout */
} FreyaEmbedConfig;

/* Native function callback. Arguments are borrowed; write the
   result to *result_out. Return 0 on success. Return nonzero
   with a message in error to make the Freya call a runtime
   error at its call site. */
typedef int (*FreyaEmbedNative)(void *userdata,
                                const FreyaEmbedValue *args,
                                size_t argc,
                                FreyaEmbedValue *result_out,
                                char *error, size_t error_capacity);

FREYA_API FreyaEmbedVm *freya_embed_create(const FreyaEmbedConfig *config);
FREYA_API void freya_embed_destroy(FreyaEmbedVm *vm);

/* Registers a native function Freya code calls by name with
   the declared scalar signature; calls are type-checked like
   Freya functions. Register before loading source. Source may
   declare the same boundary explicitly, as in
   host function host_add(x: int, y: int) -> int: a
   declaration of the registered name with a matching
   signature is satisfied by the registration, and a
   declaration whose signature differs is an error when the
   source loads or generates. A host declaration with no
   registration loads and type-checks; calling it is the
   runtime error "host function is not registered". */
FREYA_API FreyaEmbedStatus freya_embed_register_native(
    FreyaEmbedVm *vm, const char *name,
    const FreyaEmbedKind *param_kinds, size_t param_count,
    FreyaEmbedKind return_kind, FreyaEmbedNative callback,
    void *userdata);

/* Registers a native function with a full Freya signature,
   for example "Function(int[], Map<string, int>) -> Point". Types
   are checked like Freya declarations, and values cross as
   trees. Register before loading source. */
FREYA_API FreyaEmbedStatus freya_embed_register_native_typed(
    FreyaEmbedVm *vm, const char *name, const char *signature,
    FreyaEmbedNative callback, void *userdata);

/* Generates a self-contained C++20 translation unit from
   source that declares main, with every host function
   reachable from main in generated form, whether it was
   registered here, declared in source with host function,
   or both: the
   generated program calls the callback the host registers
   by the declared name with freya_cpp_register_host
   (declared in the generated file) before main runs, for
   example from a static initializer in a second translation
   unit linked beside it. The freya CLI generates the same
   form from source declarations alone, with no registration
   here. Values cross as trees with the FreyaEmbedValue
   layout; the generated file names the exact types. A
   reachable native whose signature cannot cross as a tree
   (void, int, float, bool, string, array, map, struct,
   tuple, enum, set, range, or ptr) is an error here, not
   in the generated program.
   On success *cpp_out owns a malloc string the caller
   frees with free. Register natives before generating,
   exactly as before loading. The loaded program, if any,
   is unchanged. A program that reaches the std/crypto hash
   functions, std/tcp sockets, or std/https requests also
   links the bundled support archive; use
   freya_embed_generate_cpp_ex to learn whether it does and
   freya_embed_cpp_support_bundle_copy to obtain the archive
   bytes to write beside the generated file. */
FREYA_API FreyaEmbedStatus freya_embed_generate_cpp(
    FreyaEmbedVm *vm, const char *name, const char *source,
    char **cpp_out);

/* freya_embed_generate_cpp with the support-archive report:
   on success *uses_support_bundle_out is set exactly when
   the generated program reaches a primitive the bundled
   support archive provides, so the host writes the archive
   beside the generated file; a program that reaches none of
   them needs no archive. uses_support_bundle_out may be
   NULL when the host does not need the report. */
FREYA_API FreyaEmbedStatus freya_embed_generate_cpp_ex(
    FreyaEmbedVm *vm, const char *name, const char *source,
    char **cpp_out, int *uses_support_bundle_out);

/* The bundled support archive for generated C++ programs:
   the support engine plus mbedTLS, nghttp2, zlib, brotli,
   and LibTomCrypt at the exact versions the engine was
   built against, for this platform and C runtime. Write
   these bytes beside the generated file under
   freya_embed_cpp_support_bundle_filename and link that
   sibling archive in the compile command the generated
   header names; no distribution library path is involved,
   and system copies of the dependencies must not be
   substituted. The filename is
   "libfreya_cpp_support_bundle.a", or
   "freya_cpp_support_bundle.lib" on Windows. */
FREYA_API const char *freya_embed_cpp_support_bundle_filename(
    void);
FREYA_API size_t freya_embed_cpp_support_bundle_length(void);

/* Copies the support archive into destination, which must
   hold freya_embed_cpp_support_bundle_length() bytes.
   Returns FREYA_EMBED_OK on success and FREYA_EMBED_ERROR
   when destination is NULL, capacity is too small, or the
   embedded archive cannot be inflated. */
FREYA_API FreyaEmbedStatus freya_embed_cpp_support_bundle_copy(
    unsigned char *destination, size_t capacity);

/* Host registration for generated C++ programs. The
   generated translation unit from freya_embed_generate_cpp
   implements freya_cpp_register_host; the embedding library
   does not, so a host program that calls it links the
   generated file beside its own. The value tree and
   callback types are the embedding types above, so one
   callback serves both the VM and the generated program.
   Register each reachable host function by its declared
   name before main runs, for example from a static
   initializer. Returns 0 on
   success, 1 for an unknown name, 2 for a name already
   registered, and 3 for a null callback. */
typedef FreyaEmbedValue FreyaCppHostValue;
typedef FreyaEmbedNative FreyaCppHostCallback;
int freya_cpp_register_host(const char *name,
                            FreyaCppHostCallback callback,
                            void *userdata);

/* Library version string, for example "0.2.0". */
FREYA_API const char *freya_embed_version(void);

/* Loads and compiles source. name is the display path used in
   diagnostics; imports resolve through the module tree
   declared in the nearest build.frey at or above it, or the
   builtin std crate. Loading again replaces the program;
   native registrations persist. */
FREYA_API FreyaEmbedStatus freya_embed_load_source(FreyaEmbedVm *vm,
                                         const char *name,
                                         const char *source);
FREYA_API FreyaEmbedStatus freya_embed_load_file(FreyaEmbedVm *vm,
                                       const char *path);

/* Calls an entry-module function by name. Argument kinds must
   match the declared parameters. On FREYA_EMBED_EXITED,
   *exit_code_out (when non-NULL) holds the exit code. */
FREYA_API FreyaEmbedStatus freya_embed_call(FreyaEmbedVm *vm, const char *name,
                                  const FreyaEmbedValue *args,
                                  size_t argc,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out);

/* Runs main() when the loaded program declares one. */
FREYA_API FreyaEmbedStatus freya_embed_run_main(FreyaEmbedVm *vm,
                                      int *exit_code_out);

/* Evaluates one expression against the loaded program and its
   native functions. The expression
   is type-checked as int, float, bool, string, then void, in
   that order; the first type it checks as is the result kind.
   Only the evaluation runs, exactly once. */
FREYA_API FreyaEmbedStatus freya_embed_eval(FreyaEmbedVm *vm,
                                  const char *expression,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out);

/* Message for the most recent FREYA_EMBED_ERROR, or "". */
FREYA_API const char *freya_embed_last_error(const FreyaEmbedVm *vm);

#ifdef __cplusplus
}
#endif

#endif
