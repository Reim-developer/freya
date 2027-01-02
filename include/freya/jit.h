#ifndef FREYA_JIT_H
#define FREYA_JIT_H

#include <stddef.h>
#include <stdint.h>

#include "freya/vm.h"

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
 * scalar subset (integer/float/boolean/void, typed arithmetic, jumps, calls
 * to scalar-signature functions, and the print, assert, abs, min, max,
 * sqrt, floor, and ceil builtins over proven scalar operands) compile
 * to native code over 8-byte
 * scalar slots. A reference parameter or return looks like its
 * pointee kind in that signature, so the scalar path always
 * declines a reference signature and every reference opcode:
 * copying the scalar would lose the alias. Eligible frames hold
 * only scalars, so they contain no heap references and need no
 * GC roots by construction.
 *
 * General path: every other function compiles whole, whatever its
 * signature and body: strings, arrays, structs, tuples, enums,
 * maps, sets, closures and cells, reference parameters, returns,
 * locals, fields, and identity, method and core-method calls,
 * iterator adapters, builtins, std calls, sized numerics, character,
 * ranges, slicing, membership, exponent, floor division, and string
 * interpolation. The reference opcodes (make, dereference,
 * identity, reference path load, raw path store) call the shared
 * VM handlers through the runtime helpers, and local load, store,
 * and increment dereference capture and reference cells inline
 * exactly as the VM handlers do, so an alias in a native frame
 * names the same place as on the VM. A closure capturing a
 * reference still runs its body on the VM. The native frame holds
 * FreyaValue locals and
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
 * Generator bodies compile on the general path as native state
 * machines: the resume entry dispatches on the saved bytecode
 * offset after the suspending YIELD, the YIELD helper records the
 * yielded value and resume offset and returns to the puller, and
 * the locals and operand stack stay in the heap FreyaValue slots
 * as owned references (the GC roots) while suspended.
 *
 * On-stack replacement tiers a running VM frame up at a loop
 * head: when a function's back edge has been taken the threshold
 * number of times, the VM compiles it with freya_jit_compile_osr
 * and transfers the live frame into native code at the loop
 * head. The general path reuses the resume dispatch (the entry
 * compares resume_offset against every loop head as well as every
 * post-YIELD offset) with the frame buffer holding the copied
 * locals and operand stack as owned references. The scalar path
 * reads the loop head from the context osr_offset selector and
 * the locals and operand slots from the argument array; scalar
 * frames hold no heap references, so the transfer needs no GC
 * roots. OSR-compiled scalar code skips the small-callee
 * inlining transform, because inlining remaps locals and offsets
 * and a live frame must transfer slot for slot; code compiled
 * the ordinary way is never entered mid-frame. There is no
 * deoptimization: once a frame tiers up it finishes natively,
 * and a frame that cannot transfer (a generator body, which
 * tiers up on pulls instead, or a debugger session) finishes on
 * the VM. Calls cross the boundary in both directions under one
 * shared limit of 256 nested calls.
 *
 * Small leaf callees inline into both paths as a bytecode
 * transform (inline.c): the callee locals live in an inline area
 * after the caller's, its RETURN becomes a jump to the splice
 * exit, and the call site keeps only the finalizer drain and the
 * shared depth check, so a hot reference-parameter leaf pays no
 * per-call frame setup and its alias names the same place as on
 * the VM. Diagnostics map back to the callee through the error
 * map, and helper calls from an inlined body attribute their
 * span and chunk operands to the callee through the frame. A
 * general caller that is a generator or async body never
 * inlines, because its suspended slots are the function's own
 * layout; an ordinary general caller inlines and its resume
 * dispatch maps original loop heads to transformed offsets, so
 * on-stack replacement still transfers exactly.
 *
 * On unsupported platforms every function is ineligible and
 * execution is exactly the VM path; executable-memory allocation
 * failure also falls back to the VM. See docs/advanced/jit.md for the
 * platform matrix and the Windows SEH and macOS hardened-runtime
 * limits. */

/* Implemented by the VM; scalar generated code calls it for Freya
   calls. Args are scalar bit patterns in parameter order. On
   failure the context error fields describe the diagnostic. */
int64_t freya_jit_call_helper(FreyaJitContext *context,
                              const int64_t *args, int callee_index,
                              int caller_index, int call_offset);

/* Implemented by the VM; scalar generated code calls it for the
   print builtin. Packed is the builtin id in the
   low byte and the eligibility-proven operand kind above it;
   bits is the operand bit pattern. On failure the context
   error fields describe the diagnostic. */
void freya_jit_scalar_builtin_helper(FreyaJitContext *context,
                                     int64_t bits, int packed,
                                     int caller_index,
                                     int call_offset);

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
/* Compiles one eligible function for on-stack replacement: the
   resulting code may be entered at any loop head with a live
   frame (see the OSR contract above), and at offset 0 for an
   ordinary call. Scalar code compiled this way does not inline
   small callees. Returns NULL exactly when freya_jit_compile
   would. */
FreyaJitCode *freya_jit_compile_osr(
    const FreyaCompiledProgram *program, size_t function_index);
FreyaJitKind freya_jit_code_kind(const FreyaJitCode *code);
FreyaJitEntry freya_jit_code_entry(const FreyaJitCode *code);
FreyaJitGeneralEntry
freya_jit_code_general_entry(const FreyaJitCode *code);
size_t freya_jit_code_max_stack(const FreyaJitCode *code);
/* Local slots below the native operand stack: the function's
   max_locals, plus the inline area when small callees were
   inlined into general-path code. */
size_t freya_jit_code_locals(const FreyaJitCode *code);
void freya_jit_code_free(FreyaJitCode *code);
/* 1 when Windows unwind information is registered for this code
   with RtlAddFunctionTable, so RtlLookupFunctionEntry finds it
   and SEH can unwind through the generated frame. Always 0 on
   other platforms, where no such registration exists. */
int freya_jit_code_has_unwind(const FreyaJitCode *code);

/* Scalar bit-pattern conversion shared by VM and JIT paths. */
int64_t freya_jit_value_bits(FreyaValue value);
FreyaValue freya_jit_bits_value(FreyaTypeKind kind, int64_t bits);

/* The interface table the VM calls through. The dependency runs
   one way, JIT on VM: the JIT library's runtime helpers call the
   VM opcode handlers, and the VM reaches native compilation only
   through this table, which the embedder supplies in
   FreyaVmOptions. Supplying NULL runs the bytecode VM only. */
const FreyaJitInterface *freya_jit_interface(void);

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
/* Finalizer drain at an inlined call site: the drain a real call
   performs before the callee body can observe the program,
   without entering a frame. Packed is unused. */
int freya_jit_op_drain(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset);
int freya_jit_op_call_value(FreyaJitContext *context,
                            FreyaJitFrame *frame, uint64_t packed,
                            int offset);
/* Dynamic splice exit writeback, taken only while a sort
   comparator guard is active: packed names the inline self
   slot and the inline local holding the dynamic value, and
   the shared writeback moves self into the dynamic value
   (or abandons it with the sort guard diagnostic) and
   releases the dynamic value. The result stays on the
   operand stack. */
int freya_jit_op_dynamic_writeback(FreyaJitContext *context,
                                   FreyaJitFrame *frame,
                                   uint64_t packed, int offset);
int freya_jit_op_core_method(FreyaJitContext *context,
                             FreyaJitFrame *frame, uint64_t packed,
                             int offset);
/* Deferred cleanups. Packed: opcode, then for DEFER_PUSH
   the segment watermark and segment locals end in the
   general frame, for DEFER_RUN the cleanup count. The
   closure operand transfers into the shared defer record;
   a run releases each segment's watermark locals and calls
   its closure with the operand stack untouched. */
int freya_jit_op_defer(FreyaJitContext *context,
                       FreyaJitFrame *frame, uint64_t packed,
                       int offset);
/* Registers a proven-local deferred cleanup with its
   captures inline in the record instead of allocating its
   closure: generated code writes the record itself when
   capacity remains and no finalizer is queued, and takes
   this helper otherwise. Packed: the cleanup function,
   its capture count, the segment watermark, and the
   segment locals end; the captures stand on top of the
   operand stack and move into the record. A finalizer
   drain failure at entry leaves the captures on the
   operand stack and the cleanup unregistered, exactly as
   a failed closure creation did. */
int freya_jit_op_defer_register(FreyaJitContext *context,
                                FreyaJitFrame *frame,
                                uint64_t packed, int offset);
int freya_jit_op_return(FreyaJitContext *context, FreyaJitFrame *frame,
                        uint64_t packed, int offset);
/* YIELD: packed is the bytecode offset to resume at (the
   instruction after YIELD). Moves the yielded value into the
   frame, records the resume offset, and reports suspension; the
   native code then exits through its epilogue exactly as for a
   return, leaving locals and operand slots owned in the buffer. */
int freya_jit_op_yield(FreyaJitContext *context, FreyaJitFrame *frame,
                       uint64_t packed, int offset);
/* AWAIT: packed is the resume offset. A ready future pushes its
   result and returns 0 so native code continues; a pending one
   records suspension like YIELD and returns nonzero; a failed
   one records the runtime error and returns nonzero. */
int freya_jit_op_await(FreyaJitContext *context, FreyaJitFrame *frame,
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
/* value_or and the is_some/is_none/is_success/is_failure
   tests on a slotted enumeration receiver, guarded in
   generated code to that shape with no finalizer queued:
   the winner transfers instead of copying, the loser
   releases exactly once, and generated code drains any
   finalizer that release queued. */
void freya_jit_enum_value_or_slotted(FreyaValue *sp);
void freya_jit_enum_is_slotted(FreyaValue *sp, uint16_t variant_zero);
void freya_jit_build_array(FreyaValue *sp, uint16_t count);
void freya_jit_build_tuple(FreyaValue *sp, uint16_t count);
void freya_jit_build_enum(FreyaValue *sp, const FreyaIrEnumDecl *decl,
                          uint16_t variant);
/* The wider-payload map get and get_or probe result: the
   inline probe already located the entry, so this retains
   the stored value it names, wraps it in the option
   declaration for a get (a null declaration for get_or,
   whose result is the value itself), lands the result in
   the receiver slot, and releases the receiver and key
   operands in the VM's order. Generated code drains any
   finalizer the allocation or releases queued. */
void freya_jit_option_wide(FreyaValue *slots,
                           const FreyaValue *stored,
                           const FreyaIrEnumDecl *decl);
/* The wider-payload map insert and remove probe results:
   the inline probe already located the entry (and, for a
   remove, its bucket slot, with the compaction trigger
   already proved clear in generated code), so these
   finish the mutation with the VM's transfer and release
   order instead of the general helper re-probing. An
   insert releases the key operand, moves the new value
   into the entry, and wraps the transferred previous
   value; a remove tombstones the entry and bucket, drops
   the live count, releases the removed key, and wraps
   the transferred previous value before releasing the
   key operand. Both land the result in the receiver
   slot before releasing the receiver operand last.
   Generated code drains any finalizer the allocation or
   releases queued. */
void freya_jit_map_insert_wide(FreyaValue *slots,
                               FreyaValue *entry,
                               const FreyaIrEnumDecl *decl);
void freya_jit_map_remove_wide(FreyaValue *slots,
                               FreyaValue *entry,
                               uint64_t *bucket,
                               const FreyaIrEnumDecl *decl);
void freya_jit_build_struct(FreyaValue *sp,
                            const FreyaIrStructDecl *decl,
                            const uint8_t *fields, uint16_t count);
/* BUILD_STRUCT_FUSED specialized helper: operands points
   at the instruction operands (structure index, count,
   field indexes, fused descriptors) in the chunk, and
   program resolves the structure and enum declarations. */
void freya_jit_build_struct_fused(FreyaValue *sp,
                                  const FreyaCompiledProgram *program,
                                  const uint8_t *operands,
                                  uint16_t count);
/* BUILD_TUPLE_FUSED specialized helper: operands points
   at the instruction operands (count, fused count,
   fused descriptors) in the chunk, and program
   resolves the enum declarations. */
void freya_jit_build_tuple_fused(FreyaValue *sp,
                                 const FreyaCompiledProgram *program,
                                 const uint8_t *operands,
                                 uint16_t count);
/* BUILD_ENUM_FUSED specialized helper: operands points
   at the instruction operands (enumeration, variant,
   payload structure or 0xFFFF, count, field indexes of
   a structure payload, fused descriptors) in the
   chunk, and program resolves the declarations. */
/* BUILD_ARRAY_FUSED specialized helper: operands points
   at the instruction operands (count, fused count,
   fused descriptors) in the chunk, and program
   resolves the enum declarations. */
void freya_jit_build_array_fused(FreyaValue *sp,
                                 const FreyaCompiledProgram *program,
                                 const uint8_t *operands,
                                 uint16_t count);
void freya_jit_build_enum_fused(FreyaValue *sp,
                                const FreyaCompiledProgram *program,
                                const uint8_t *operands,
                                uint16_t count);
void freya_jit_make_cell(FreyaValue *sp);
void freya_jit_concat(FreyaValue *sp);
/* Concat whose result the next instruction stores straight
   back into target: the VM store-back copy-on-write check
   (refcount 2, same string) so s += chunk grows in place. */
void freya_jit_concat_storeback(FreyaValue *sp, FreyaValue *target);
void freya_jit_release_slot(FreyaValue *slot);
void freya_jit_retain_into(FreyaValue *destination,
                           const FreyaValue *source);
void freya_jit_store_slot(FreyaValue *target, FreyaValue *value);

#endif
