#ifndef FREYA_JIT_INTERNAL_H
#define FREYA_JIT_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "jit/emit.h"
#include "freya/jit.h"
#include "freya/bytecode.h"

#define FREYA_JIT_X86_64 (FREYA_JIT_SUPPORTED && FREYA_JIT_ARCH_X86_64)
#define FREYA_JIT_ARM64 (FREYA_JIT_SUPPORTED && FREYA_JIT_ARCH_ARM64)
#if defined(_WIN32)
#define FREYA_JIT_WINDOWS 1
#else
#define FREYA_JIT_WINDOWS 0
#endif

int freya_jit_analyze(const FreyaCompiledProgram *program,
                      size_t function_index, FreyaJitKind *kind_out,
                      size_t *max_stack_out, int32_t *depths);

/* A caller chunk with small leaf callees spliced in; see
   inline.c for the rules and the diagnostic mapping. The
   general-path form also carries the proven operand depth at
   every transformed offset and the entry map from each original
   caller offset to its transformed offset (SIZE_MAX where the
   offset is not an instruction boundary), which the resume
   dispatch uses for on-stack replacement loop heads. Both are
   NULL for the scalar form, whose emitter needs neither. */
typedef struct {
    FreyaChunk chunk;
    FreyaCompiledFunction function;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
    int32_t *depths;
    size_t *entry_map;
    /* Per transformed constant index, the original constant in
       the caller or callee chunk. General emission bakes the
       constant address into native code, and the transformed
       constants array is freed after compilation, so the baked
       address must name the program-owned original. NULL for
       the scalar form, which bakes scalar bits instead. */
    const FreyaValue **constant_ptrs;
    size_t max_stack;
} FreyaJitInlined;

int freya_jit_inline_small_callees(const FreyaCompiledProgram *program,
                                   size_t function_index,
                                   size_t caller_max_stack,
                                   FreyaJitInlined *out);
/* General-path form: caller_depths is the proven operand depth
   at every caller bytecode offset. */
int freya_jit_inline_general_callees(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths,
    FreyaJitInlined *out);
void freya_jit_inlined_free(FreyaJitInlined *inlined);

int freya_jit_scalar_signature(const FreyaCompiledFunction *function);
/* Operand kind inference for the scalar builtins: proves, by
   dataflow over locals and the operand stack, the kind of the
   first operand at every reachable CALL_BUILTIN in a scalar
   chunk, and that every reachable builtin is one the scalar
   path emits (print, assert, abs, min, max, sqrt, floor,
   ceil) over operands of the proven kind. kinds_out, when
   non-NULL, receives that kind per bytecode offset (integer
   at offsets that are not a reachable builtin, which emission
   still emits but execution cannot reach). inline_check is
   the inlining transform's flagged-call map, or NULL for an
   ordinary chunk: a flagged call has no stack effect, because
   its arguments stay for the splice stores. Returns 0 when a
   builtin or operand kind is not proven, and the function
   then compiles on the general path instead. */
int freya_jit_scalar_builtin_shape(uint8_t builtin, uint8_t argc);
int freya_jit_scalar_builtin_kinds(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *function,
    const uint8_t *inline_check, size_t max_stack,
    uint8_t *kinds_out);
uint16_t freya_jit_read_u16(const FreyaChunk *chunk, size_t offset);
int32_t freya_jit_read_i32(const FreyaChunk *chunk, size_t offset);

/* Compiled code object shared by the scalar and general emitters. */
struct FreyaJitCode {
    void *base;
    size_t size;
    FreyaJitKind kind;
    size_t max_stack;
    size_t locals;
    FreyaJitEntry entry;
    FreyaJitGeneralEntry general_entry;
    /* Windows only: the RUNTIME_FUNCTION table registered with
       RtlAddFunctionTable, inside the code mapping after the
       code bytes, or NULL when no table is registered. */
    void *unwind_table;
};

/* Which prologue shape generated code used, so platform.c can
   build exact Windows unwind (.pdata/.xdata) information for it.
   frame_bytes is the stack allocation in the prologue (scalar
   paths and ARM64 general); epilog_offset is the native offset
   of the epilogue's first register restore (ARM64 only). The
   prologue instruction sequences themselves are documented at
   each emitter and mirrored in platform.c. */
typedef enum {
    FREYA_JIT_UNWIND_NONE = 0,
    FREYA_JIT_UNWIND_X64_SCALAR,
    FREYA_JIT_UNWIND_X64_GENERAL,
    FREYA_JIT_UNWIND_ARM64_SCALAR,
    FREYA_JIT_UNWIND_ARM64_GENERAL
} FreyaJitUnwindKind;

typedef struct {
    FreyaJitUnwindKind kind;
    size_t frame_bytes;
    size_t epilog_offset;
} FreyaJitUnwind;

/* Maps an emitted code buffer into W^X executable memory and wraps
   it as a code object, or returns NULL on allocation failure.
   Implemented in platform.c for each operating system. */
FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack,
                                         FreyaJitUnwind unwind);
/* Releases the executable mapping; implemented in platform.c. */
void freya_jit_code_release_mapping(FreyaJitCode *code);

#if FREYA_JIT_SUPPORTED
/* General-path emission for the host architecture; the caller
   proved eligibility and operand depths. */
FreyaJitCode *freya_jit_compile_general(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const int32_t *depths,
    const FreyaJitInlined *inlined);
#endif
#if FREYA_JIT_ARM64
/* Scalar-path ARM64 emission; the caller proved eligibility.
   osr_depths is NULL for ordinary compilation, otherwise the
   proven operand depth per bytecode offset for the on-stack
   replacement prologue entry (inlining is then disabled). */
FreyaJitCode *freya_jit_compile_scalar_arm64(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const FreyaJitInlined *inlined,
    const int32_t *osr_depths);
#endif

/* Integer/boolean comparison classification shared by every
   emission, and the x86-64 condition codes for it: setcc forms
   materialize the comparison, inverse jcc forms branch when it
   is false. The default arm is GE in both tables. */
static inline int freya_jit_is_integer_compare(FreyaOpcode opcode) {
    return (opcode >= FREYA_OPCODE_EQ_INTEGER &&
            opcode <= FREYA_OPCODE_GE_INTEGER) ||
           opcode == FREYA_OPCODE_EQ_BOOLEAN ||
           opcode == FREYA_OPCODE_NE_BOOLEAN;
}

static inline uint8_t freya_jit_x86_compare_setcc(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_EQ_BOOLEAN: return 0x94; /* sete */
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_NE_BOOLEAN: return 0x95; /* setne */
    case FREYA_OPCODE_LT_INTEGER: return 0x9c;  /* setl */
    case FREYA_OPCODE_LE_INTEGER: return 0x9e;  /* setle */
    case FREYA_OPCODE_GT_INTEGER: return 0x9f;  /* setg */
    default: return 0x9d;                   /* setge */
    }
}

static inline uint8_t
freya_jit_x86_compare_inverse_jcc(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_EQ_BOOLEAN: return 0x85; /* jne */
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_NE_BOOLEAN: return 0x84; /* je */
    case FREYA_OPCODE_LT_INTEGER: return 0x8d;  /* jge */
    case FREYA_OPCODE_LE_INTEGER: return 0x8f;  /* jg */
    case FREYA_OPCODE_GT_INTEGER: return 0x8e;  /* jle */
    default: return 0x8c;                   /* jl, for GE */
    }
}

#endif
