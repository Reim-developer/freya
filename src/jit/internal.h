#ifndef FREYA_JIT_INTERNAL_H
#define FREYA_JIT_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "jit/emit.h"
#include "vm/bytecode.h"

#if defined(__x86_64__) && defined(__linux__)
#define FREYA_JIT_X86_64 1
#else
#define FREYA_JIT_X86_64 0
#endif

int freya_jit_scalar_signature(const FreyaCompiledFunction *function);
uint16_t freya_jit_read_u16(const FreyaChunk *chunk, size_t offset);
int32_t freya_jit_read_i32(const FreyaChunk *chunk, size_t offset);

/* Compiled code object shared by the scalar and general codegens. */
struct FreyaJitCode {
    void *base;
    size_t size;
    FreyaJitKind kind;
    size_t max_stack;
    FreyaJitEntry entry;
    FreyaJitGeneralEntry general_entry;
};

/* Maps an emitted code buffer into W^X executable memory and wraps
   it as a code object, or returns NULL on allocation failure. */
FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack);

#if FREYA_JIT_X86_64
/* General-path codegen; caller proved eligibility and depths. */
FreyaJitCode *freya_jit_compile_general(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const int32_t *depths);
#endif

#endif
