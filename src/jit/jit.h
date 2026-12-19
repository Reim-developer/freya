#ifndef FREYA_JIT_H
#define FREYA_JIT_H

#include <stddef.h>
#include <stdint.h>

#include "vm/bytecode.h"

/* Baseline method JIT for x86-64 Linux.
 *
 * A function is eligible only when its whole body stays inside the
 * scalar subset: int/float/bool/void parameters and return, scalar
 * constants, typed arithmetic/comparison/logic opcodes, jumps, and
 * calls to scalar-signature functions. Anything else (strings,
 * arrays, structs, builtins, heap values) keeps the whole function
 * on the VM; there is no partial native execution and no deopt.
 * Because eligible frames hold only scalars, native frames contain
 * no heap references and need no GC roots by construction.
 *
 * Native code calls back into freya_jit_call_helper for every
 * Freya call, which enforces the shared 256-frame limit, compiles
 * hot callees, runs JIT-to-JIT when possible, and falls back to a
 * VM frame for unsupported callees.
 *
 * On platforms other than x86-64 Linux every function is
 * ineligible and execution is exactly the VM path. */

typedef enum {
    FREYA_JIT_OK = 0,
    FREYA_JIT_ERROR_OVERFLOW,
    FREYA_JIT_ERROR_DIVISION_BY_ZERO,
    FREYA_JIT_ERROR_MODULO_BY_ZERO,
    FREYA_JIT_ERROR_SHIFT,
    FREYA_JIT_ERROR_RECURSION_LIMIT,
    FREYA_JIT_ERROR_VM_FAILED /* diagnostic already recorded */
} FreyaJitError;

/* Shared with generated code; field offsets are part of the
   codegen contract: vm at 0, error_code at 8, error_function at
   12, error_offset at 16. */
typedef struct {
    void *vm;
    int error_code;
    int error_function;
    int error_offset;
} FreyaJitContext;

typedef int64_t (*FreyaJitEntry)(FreyaJitContext *context,
                                 const int64_t *args);

typedef struct FreyaJitCode FreyaJitCode;

/* Implemented by the VM; generated code calls it for Freya calls.
   Args are scalar bit patterns in parameter order. On failure the
   context error fields describe the diagnostic to record. */
int64_t freya_jit_call_helper(FreyaJitContext *context,
                              const int64_t *args, int callee_index,
                              int caller_index, int call_offset);

/* Eligibility scan; also reports the maximum operand-stack depth. */
int freya_jit_eligible(const FreyaCompiledProgram *program,
                       size_t function_index, size_t *max_stack_out);

/* Compiles one eligible function, or returns NULL when ineligible
   or when executable memory cannot be allocated. */
FreyaJitCode *freya_jit_compile(const FreyaCompiledProgram *program,
                                size_t function_index);
FreyaJitEntry freya_jit_code_entry(const FreyaJitCode *code);
void freya_jit_code_free(FreyaJitCode *code);

/* Scalar bit-pattern conversion shared by VM and JIT paths. */
int64_t freya_jit_value_bits(FreyaValue value);
FreyaValue freya_jit_bits_value(FreyaTypeKind kind, int64_t bits);

#endif
