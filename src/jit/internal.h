#ifndef FREYA_JIT_INTERNAL_H
#define FREYA_JIT_INTERNAL_H

#include <stdint.h>

#include "vm/bytecode.h"

#if defined(__x86_64__) && defined(__linux__)
#define FREYA_JIT_X86_64 1
#else
#define FREYA_JIT_X86_64 0
#endif

int freya_jit_scalar_signature(const FreyaCompiledFunction *function);
int freya_jit_operand_length(FreyaOpcode opcode);
uint16_t freya_jit_read_u16(const FreyaChunk *chunk, size_t offset);
int32_t freya_jit_read_i32(const FreyaChunk *chunk, size_t offset);

#endif
