#ifndef FREYA_JIT_H
#define FREYA_JIT_H

#include <stddef.h>
#include <stdint.h>

#include "vm/bytecode.h"

/* Supported JIT targets: x86-64 and ARM64 on Linux, macOS, and
   Windows. Every other architecture or operating system runs the
   VM only. Tests use FREYA_JIT_SUPPORTED to assert that native
   compilation actually happens on every claimed cell instead of
   silently falling back. */
#if defined(__x86_64__) || defined(_M_X64)
#define FREYA_JIT_ARCH_X86_64 1
#else
#define FREYA_JIT_ARCH_X86_64 0
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
#define FREYA_JIT_ARCH_ARM64 1
#else
#define FREYA_JIT_ARCH_ARM64 0
#endif
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
#define FREYA_JIT_OS_SUPPORTED 1
#else
#define FREYA_JIT_OS_SUPPORTED 0
#endif
#define FREYA_JIT_SUPPORTED                                                   \
    ((FREYA_JIT_ARCH_X86_64 || FREYA_JIT_ARCH_ARM64) &&                       \
     FREYA_JIT_OS_SUPPORTED)

/* Baseline method JIT for x86-64 and ARM64 on Linux, macOS,
 * and Windows, two paths.
 *
 * Scalar path: functions whose signature and body stay inside the
 * scalar subset (int/float/bool/void, typed arithmetic, jumps, calls
 * to scalar-signature functions) compile to native code over 8-byte
 * scalar slots. Eligible frames hold only scalars, so they contain
 * no heap references and need no GC roots by construction.
 *
 * General path: every other function compiles whole, whatever its
 * signature and body: strings, arrays, structs, tuples, enums,
 * maps, sets, closures and cells, method and core-method calls,
 * iterator adapters, builtins, std calls, sized numerics, char,
 * ranges, slicing, membership, exponent, floor division, and string
 * interpolation. The native frame holds FreyaValue locals and
 * operand-stack slots in a heap buffer that is also the VM value
 * stack while the function runs, so shared VM opcode handlers and
 * nested VM frames operate on exactly the values native code sees.
 * Simple operations (constant retain, local load/store/release,
 * pop/dup, scalar arithmetic and comparison, jumps) are emitted
 * natively; complex opcodes call per-category runtime helpers with
 * operands baked into the native code. Every heap reference in the
 * frame is an owned reference-count reference exactly as on the VM
 * stack, so the cycle collector needs no native-frame scanning:
 * owned references are the roots, and trial deletion preserves
 * anything they reach.
 *
 * The one ineligible form is a generator body: YIELD suspends and
 * later resumes, which a native frame cannot do, so generator
 * functions stay on the VM. Functions a generator calls still
 * compile on their own. There is no partial native execution and no
 * deoptimization. Calls cross the boundary in both directions under
 * one shared limit of 256 nested calls.
 *
 * On unsupported platforms every function is ineligible and
 * execution is exactly the VM path; executable-memory allocation
 * failure also falls back to the VM. See docs/advanced/jit.md for the
 * platform matrix and the Windows SEH and macOS hardened-runtime
 * limits. */

typedef enum {
    FREYA_JIT_OK = 0,
    FREYA_JIT_ERROR_OVERFLOW,
    FREYA_JIT_ERROR_DIVISION_BY_ZERO,
    FREYA_JIT_ERROR_MODULO_BY_ZERO,
    FREYA_JIT_ERROR_SHIFT,
    FREYA_JIT_ERROR_RECURSION_LIMIT,
    FREYA_JIT_ERROR_VM_FAILED /* diagnostic already recorded */
} FreyaJitError;

typedef enum {
    FREYA_JIT_NONE = 0,
    FREYA_JIT_SCALAR,
    FREYA_JIT_GENERAL
} FreyaJitKind;

/* Shared with generated code; field offsets are part of the
   codegen contract: vm at 0, error_code at 8, error_function at
   12, error_offset at 16, depth_ptr at 24, scalar_entries at 32,
   jit_calls_ptr at 40. Scalar generated code calls an already
   compiled scalar callee directly through scalar_entries (one
   FreyaJitEntry per function, NULL until compiled) after checking
   and accounting the shared call depth through depth_ptr, exactly
   as the call helper does; uncompiled callees still go through
   the helper, which counts calls and compiles hot functions.
   jit_calls_ptr, when non-NULL, counts native entries for the
   run statistics. */
typedef struct {
    void *vm;
    int error_code;
    int error_function;
    int error_offset;
    size_t *depth_ptr;
    void **scalar_entries;
    size_t *jit_calls_ptr;
} FreyaJitContext;

typedef int64_t (*FreyaJitEntry)(FreyaJitContext *context,
                                 const int64_t *args);

/* General-path native frame, shared with generated code. Field
   offsets are part of the codegen contract and asserted in
   general.c: slots 0, sp 8, count_ptr 88. slots is the locals plus
   operand-stack buffer (locals first, operand stack above them);
   sp is the operand-stack top pointer native code maintains and
   stores back on every exit; count_ptr points at the VM stack
   count native code synchronizes before helper calls. result is
   the owned return value once returned is set. */
typedef struct {
    FreyaValue *slots;
    FreyaValue *sp;
    size_t capacity;
    size_t locals;
    size_t function_index;
    FreyaValue *writeback_value;
    FreyaValue result;
    int returned;
    size_t *count_ptr;
} FreyaJitFrame;

typedef int (*FreyaJitGeneralEntry)(FreyaJitContext *context,
                                    FreyaJitFrame *frame);

typedef struct FreyaJitCode FreyaJitCode;

/* Implemented by the VM; scalar generated code calls it for Freya
   calls. Args are scalar bit patterns in parameter order. On
   failure the context error fields describe the diagnostic. */
int64_t freya_jit_call_helper(FreyaJitContext *context,
                              const int64_t *args, int callee_index,
                              int caller_index, int call_offset);

/* Eligibility and validation scan. Reports the path a function
   would take, its maximum operand-stack depth, and optionally the
   proven stack depth at every bytecode offset (-1 unreachable). */
int freya_jit_analyze(const FreyaCompiledProgram *program,
                      size_t function_index, FreyaJitKind *kind_out,
                      size_t *max_stack_out, int32_t *depths_out);
int freya_jit_eligible(const FreyaCompiledProgram *program,
                       size_t function_index, size_t *max_stack_out);

/* Compiles one eligible function, or returns NULL when ineligible
   or when executable memory cannot be allocated. */
FreyaJitCode *freya_jit_compile(const FreyaCompiledProgram *program,
                                size_t function_index);
FreyaJitKind freya_jit_code_kind(const FreyaJitCode *code);
FreyaJitEntry freya_jit_code_entry(const FreyaJitCode *code);
FreyaJitGeneralEntry
freya_jit_code_general_entry(const FreyaJitCode *code);
size_t freya_jit_code_max_stack(const FreyaJitCode *code);
void freya_jit_code_free(FreyaJitCode *code);

/* Scalar bit-pattern conversion shared by VM and JIT paths. */
int64_t freya_jit_value_bits(FreyaValue value);
FreyaValue freya_jit_bits_value(FreyaTypeKind kind, int64_t bits);

/* General-path runtime helpers, called from generated code with
   operands baked in as packed immediates. Each returns 0 on
   success and -1 when the VM recorded a failure, after restoring
   the frame fields to the exact owned stack contents. */
int freya_jit_op_binary(FreyaJitContext *context, FreyaJitFrame *frame,
                        uint64_t packed, int offset);
int freya_jit_op_unary(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset);
int freya_jit_op_build(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset);
int freya_jit_op_call(FreyaJitContext *context, FreyaJitFrame *frame,
                      uint64_t packed, int offset);
int freya_jit_op_call_value(FreyaJitContext *context,
                            FreyaJitFrame *frame, uint64_t packed,
                            int offset);
int freya_jit_op_core_method(FreyaJitContext *context,
                             FreyaJitFrame *frame, uint64_t packed,
                             int offset);
int freya_jit_op_return(FreyaJitContext *context, FreyaJitFrame *frame,
                        uint64_t packed, int offset);
/* Specialized helpers for operations that cannot fail and never
   grow the stack: generated code passes its operand-stack top
   pointer directly, with no stack-count synchronization, span
   lookup, or frame reload, and adjusts the top itself. Each
   consumes its operands exactly once and writes the result into
   the leftmost operand slot. */
void freya_jit_field_load(FreyaValue *sp, uint16_t field);
void freya_jit_enum_tag(FreyaValue *sp);
void freya_jit_enum_payload(FreyaValue *sp);
void freya_jit_build_array(FreyaValue *sp, uint16_t count);
void freya_jit_build_tuple(FreyaValue *sp, uint16_t count);
void freya_jit_build_enum(FreyaValue *sp, const FreyaEnumDecl *decl,
                          uint16_t variant);
void freya_jit_build_struct(FreyaValue *sp,
                            const FreyaStructDecl *decl,
                            const uint8_t *fields, uint16_t count);
void freya_jit_make_cell(FreyaValue *sp);
void freya_jit_concat(FreyaValue *sp);
void freya_jit_release_slot(FreyaValue *slot);
void freya_jit_retain_into(FreyaValue *destination,
                           const FreyaValue *source);
void freya_jit_store_slot(FreyaValue *target, FreyaValue *value);

#endif
