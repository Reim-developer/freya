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
 * Sandbox: embedding is deny-by-default. A NULL config
 * grants no capability; every grant is named in the config
 * mask, and freya_embed_config_unrestricted is the explicit
 * grant-everything configuration. FreyaEmbedConfig carries
 * an explicit capability mask (file, environment, exit,
 * FFI, threads, stdin, network), an
 * instruction budget, and a memory cap. A capability the mask
 * omits makes the corresponding std operation a runtime error
 * at its call site. The instruction budget counts bytecode
 * instructions and disables the JIT for the run, so native
 * loops cannot bypass it. The memory cap bounds accounted live
 * heap bytes and likewise disables the JIT for the run, so
 * cap recovery unwinds on the bytecode VM; exceeding it
 * unwinds the call, releases its heap, and leaves the VM
 * usable for the next call. Budget
 * and capability failures are ordinary runtime errors.
 *
 * Threading: a VM is used from one thread at a time. Freya
 * threads spawned inside a program run on their own heaps;
 * see the guide. Distinct VMs on distinct threads are
 * independent.
 *
 * Values crossing the boundary are trees: void, integer, float,
 * boolean, string, array, map, struct, tuple, enum (including
 * Maybe and Result), set, range, and ptr. Constructors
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
#define FREYA_VERSION_MINOR 3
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
    FREYA_EMBED_INTEGER,
    FREYA_EMBED_FLOAT,
    FREYA_EMBED_BOOLEAN,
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
    /* integer_value is the start, items[0] is an integer end, count
       is 1, and boolean_value is the inclusive flag. */
    FREYA_EMBED_RANGE,
    /* integer_value holds the address bits. */
    FREYA_EMBED_PTR
} FreyaEmbedKind;

typedef struct FreyaEmbedValue FreyaEmbedValue;
struct FreyaEmbedValue {
    FreyaEmbedKind kind;
    int64_t integer_value;
    double float_value;
    int boolean_value;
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
    value.integer_value = 0;
    value.float_value = 0;
    value.boolean_value = 0;
    value.string_value = NULL;
    value.items = NULL;
    value.keys = NULL;
    value.field_names = NULL;
    value.type_name = NULL;
    value.count = 0;
    return value;
}

static inline FreyaEmbedValue freya_embed_integer(int64_t number) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_INTEGER;
    value.integer_value = number;
    return value;
}

static inline FreyaEmbedValue freya_embed_float(double number) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_FLOAT;
    value.float_value = number;
    return value;
}

static inline FreyaEmbedValue freya_embed_boolean(int boolean) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_BOOLEAN;
    value.boolean_value = boolean != 0;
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
    value.integer_value = start;
    value.boolean_value = inclusive != 0;
    value.items =
        (FreyaEmbedValue *)malloc(sizeof *value.items);
    if (value.items != NULL) {
        value.items[0] = freya_embed_integer(end);
        value.count = 1;
    }
    return value;
}

static inline FreyaEmbedValue freya_embed_ptr(void *pointer) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_PTR;
    value.integer_value = (int64_t)(uintptr_t)pointer;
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
    /* Explicit capability mask; 0 grants nothing. Bits
       outside FREYA_EMBED_CAP_ALL grant nothing. */
    unsigned capabilities;
    size_t instruction_budget; /* 0 = unlimited */
    size_t memory_cap;         /* bytes, 0 = unlimited */
    int jit_enabled;
    FILE *output; /* print destination, NULL = stdout */
} FreyaEmbedConfig;

/* The deny-by-default configuration: no capabilities, no
   instruction budget, no memory cap, JIT enabled, output to
   stdout. Passing NULL to freya_embed_create is exactly
   passing this configuration; it grants nothing. Start from
   it and add only the capability bits the embedded program
   needs. */
FREYA_API FreyaEmbedConfig freya_embed_config_default(void);

/* The unrestricted configuration: every capability
   (FREYA_EMBED_CAP_ALL), no instruction budget, no memory
   cap, JIT enabled, output to stdout, like the CLI. This is
   the only way to grant every capability at once, and the
   call site says so by name. */
FREYA_API FreyaEmbedConfig freya_embed_config_unrestricted(void);

/* Native function callback. Arguments are borrowed; write the
   result to *result_out. Return 0 on success. Return nonzero
   with a message in error to make the Freya call a runtime
   error at its call site. */
typedef int (*FreyaEmbedNative)(void *userdata,
                                const FreyaEmbedValue *args,
                                size_t argc,
                                FreyaEmbedValue *result_out,
                                char *error, size_t error_capacity);

/* Creates a VM. A NULL config is the deny-by-default
   configuration from freya_embed_config_default: it grants
   no capability. Grant capabilities only by naming them in
   a config, or by passing the explicit unrestricted
   configuration. */
FREYA_API FreyaEmbedVm *freya_embed_create(const FreyaEmbedConfig *config);
FREYA_API void freya_embed_destroy(FreyaEmbedVm *vm);

/* Registers a native function Freya code calls by name with
   the declared scalar signature; calls are type-checked like
   Freya functions. Register before loading source. Source may
   declare the same boundary explicitly, as in
   native function native_add(x: integer, IMMUTABLE VALUE y: integer) returns integer: a
   declaration of the registered name with a matching
   signature is satisfied by the registration, and a
   declaration whose signature differs is an error when the
   source loads. A native declaration with no
   registration loads and type-checks; calling it is the
   runtime error "native function is not registered". */
FREYA_API FreyaEmbedStatus freya_embed_register_native(
    FreyaEmbedVm *vm, const char *name,
    const FreyaEmbedKind *param_kinds, size_t param_count,
    FreyaEmbedKind return_kind, FreyaEmbedNative callback,
    void *userdata);

/* Registers a native function with a full Freya signature,
   for example "Function(IMMUTABLE VALUE integer[], IMMUTABLE VALUE Map<string, IMMUTABLE VALUE integer>) returns Point". Types
   are checked like Freya declarations, and values cross as
   trees. Register before loading source. */
FREYA_API FreyaEmbedStatus freya_embed_register_native_typed(
    FreyaEmbedVm *vm, const char *name, const char *signature,
    FreyaEmbedNative callback, void *userdata);

/* Library version string, for example "0.3.0". */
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
   is type-checked as integer, float, boolean, string, then void, in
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
