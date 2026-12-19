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
   it as a code object, or returns NULL on allocation failure.
   Implemented in platform.c for each operating system. */
FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack);
/* Releases the executable mapping; implemented in platform.c. */
void freya_jit_code_release_mapping(FreyaJitCode *code);

#if FREYA_JIT_SUPPORTED
/* General-path codegen for the host architecture; the caller
   proved eligibility and operand depths. */
FreyaJitCode *freya_jit_compile_general(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const int32_t *depths);
#endif
#if FREYA_JIT_ARM64
/* Scalar-path ARM64 codegen; the caller proved eligibility. */
FreyaJitCode *freya_jit_compile_scalar_arm64(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack);
#endif

#endif
