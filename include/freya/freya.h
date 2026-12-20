#ifndef FREYA_FREYA_H
#define FREYA_FREYA_H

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
 * heap bytes; exceeding it poisons the VM, which must then be
 * destroyed and recreated, because the heap may be mid-update
 * when the cap fires. Budget and capability failures are
 * ordinary runtime errors and leave the VM usable.
 *
 * Threading: a VM is used from one thread at a time. Freya
 * threads spawned inside a program run on their own heaps;
 * see the guide. Distinct VMs on distinct threads are
 * independent.
 *
 * Values crossing the boundary are scalars: void, int, float,
 * bool, and string. A string argument is borrowed for the
 * call; a string result is owned by the VM and stays valid
 * until the next call or destroy. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FreyaEmbedVm FreyaEmbedVm;

typedef enum {
    FREYA_EMBED_OK = 0,
    FREYA_EMBED_ERROR = 1,  /* see freya_embed_last_error */
    FREYA_EMBED_EXITED = 2  /* std.exit; see exit code out */
} FreyaEmbedStatus;

typedef enum {
    FREYA_EMBED_VOID = 0,
    FREYA_EMBED_INT,
    FREYA_EMBED_FLOAT,
    FREYA_EMBED_BOOL,
    FREYA_EMBED_STRING
} FreyaEmbedKind;

typedef struct {
    FreyaEmbedKind kind;
    int64_t int_value;
    double float_value;
    int bool_value;
    const char *string_value; /* borrowed; see ownership above */
} FreyaEmbedValue;

static inline FreyaEmbedValue freya_embed_void(void) {
    FreyaEmbedValue value;
    value.kind = FREYA_EMBED_VOID;
    value.int_value = 0;
    value.float_value = 0;
    value.bool_value = 0;
    value.string_value = NULL;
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

static inline FreyaEmbedValue freya_embed_string(const char *text) {
    FreyaEmbedValue value = freya_embed_void();
    value.kind = FREYA_EMBED_STRING;
    value.string_value = text;
    return value;
}

/* Capability bits for FreyaEmbedConfig.capabilities. */
enum {
    FREYA_EMBED_CAP_FILE = 1u << 0,
    FREYA_EMBED_CAP_ENV = 1u << 1,
    FREYA_EMBED_CAP_EXIT = 1u << 2,
    FREYA_EMBED_CAP_FFI = 1u << 3,
    FREYA_EMBED_CAP_THREAD = 1u << 4,
    FREYA_EMBED_CAP_STDIN = 1u << 5,
    FREYA_EMBED_CAP_ALL = (1u << 6) - 1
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

FreyaEmbedVm *freya_embed_create(const FreyaEmbedConfig *config);
void freya_embed_destroy(FreyaEmbedVm *vm);

/* Registers a native function Freya code calls by name with
   the declared scalar signature; calls are type-checked like
   Freya functions. Register before loading source. */
FreyaEmbedStatus freya_embed_register_native(
    FreyaEmbedVm *vm, const char *name,
    const FreyaEmbedKind *param_kinds, size_t param_count,
    FreyaEmbedKind return_kind, FreyaEmbedNative callback,
    void *userdata);

/* Loads and compiles source. name is the display path used in
   diagnostics and as the base for relative imports. Loading
   again replaces the program; native registrations persist. */
FreyaEmbedStatus freya_embed_load_source(FreyaEmbedVm *vm,
                                         const char *name,
                                         const char *source);
FreyaEmbedStatus freya_embed_load_file(FreyaEmbedVm *vm,
                                       const char *path);

/* Calls an entry-module function by name. Argument kinds must
   match the declared parameters. On FREYA_EMBED_EXITED,
   *exit_code_out (when non-NULL) holds the std.exit code. */
FreyaEmbedStatus freya_embed_call(FreyaEmbedVm *vm, const char *name,
                                  const FreyaEmbedValue *args,
                                  size_t argc,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out);

/* Runs main() when the loaded program declares one. */
FreyaEmbedStatus freya_embed_run_main(FreyaEmbedVm *vm,
                                      int *exit_code_out);

/* Evaluates one expression against the loaded program and its
   native functions, returning a scalar result. The expression
   is type-checked as int, float, bool, string, then void, in
   that order; the first type it checks as is the result kind.
   Only the evaluation runs, exactly once. */
FreyaEmbedStatus freya_embed_eval(FreyaEmbedVm *vm,
                                  const char *expression,
                                  FreyaEmbedValue *result_out,
                                  int *exit_code_out);

/* Message for the most recent FREYA_EMBED_ERROR, or "". */
const char *freya_embed_last_error(const FreyaEmbedVm *vm);

#ifdef __cplusplus
}
#endif

#endif
