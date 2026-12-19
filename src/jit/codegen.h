#ifndef FREYA_JIT_CODEGEN_H
#define FREYA_JIT_CODEGEN_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "jit/emit.h"
#include "jit/internal.h"
#include "freya/jit.h"

/* Shared template-codegen state for the scalar and general
   paths: an emit buffer, rel32 patches to bytecode targets (or the
   epilogue), and the native offset of every bytecode instruction. */

typedef struct {
    size_t pos;       /* displacement field position */
    size_t target_bc; /* bytecode target, or SIZE_MAX: epilogue */
    int kind;         /* 0: x86-64 rel32, 1: ARM64 branch imm26 */
} FreyaJitPatch;

typedef struct {
    FreyaEmitBuffer code;
    FreyaJitPatch *patches;
    size_t patch_count;
    size_t patch_capacity;
    int64_t *native_offsets; /* per bytecode offset */
    size_t function_index;
    /* Optional diagnostic map for a chunk with inlined callees:
       per transformed offset, the function and offset an error
       there is reported against. NULL for an ordinary chunk. */
    const uint32_t *error_function;
    const uint32_t *error_offset;
} FreyaJitCodegen;

/* Resolves the diagnostic attribution of an error at a bytecode
   offset in the chunk being emitted. */
static inline void freya_jit_error_site(const FreyaJitCodegen *gen,
                                        size_t bc_offset,
                                        uint32_t *function_out,
                                        uint32_t *offset_out) {
    if (gen->error_function != NULL) {
        *function_out = gen->error_function[bc_offset];
        *offset_out = gen->error_offset[bc_offset];
    } else {
        *function_out = (uint32_t)gen->function_index;
        *offset_out = (uint32_t)bc_offset;
    }
}

static inline void freya_jit_emit(FreyaJitCodegen *gen,
                                  const uint8_t *bytes, size_t count) {
    freya_emit_bytes(&gen->code, bytes, count);
}

#define FREYA_JIT_EMIT(gen, ...)                                              \
    do {                                                                      \
        const uint8_t bytes_[] = {__VA_ARGS__};                               \
        freya_jit_emit((gen), bytes_, sizeof bytes_);                         \
    } while (0)

static inline void freya_jit_add_patch(FreyaJitCodegen *gen, size_t pos,
                                       size_t target_bc) {
    if (gen->patch_count == gen->patch_capacity) {
        gen->patch_capacity =
            gen->patch_capacity == 0 ? 32 : gen->patch_capacity * 2;
        gen->patches = (FreyaJitPatch *)realloc(
            gen->patches, gen->patch_capacity * sizeof *gen->patches);
        if (gen->patches == NULL) {
            exit(2);
        }
    }
    gen->patches[gen->patch_count].pos = pos;
    gen->patches[gen->patch_count].target_bc = target_bc;
    gen->patches[gen->patch_count].kind = 0;
    gen->patch_count++;
}

/* Records an ARM64 unconditional-branch patch at the instruction
   just emitted (its imm26 field is filled in by codegen_patch). */
static inline void freya_jit_add_patch_b(FreyaJitCodegen *gen,
                                         size_t pos, size_t target_bc) {
    freya_jit_add_patch(gen, pos, target_bc);
    gen->patches[gen->patch_count - 1].kind = 1;
}

/* Emits a rel32 displacement to a bytecode target; the jump opcode
   bytes precede it. */
static inline void freya_jit_emit_jump_to(FreyaJitCodegen *gen,
                                          size_t target_bc) {
    freya_jit_add_patch(gen, gen->code.count, target_bc);
    freya_emit_u32(&gen->code, 0);
}

static inline void freya_jit_emit_mov_rax_imm64(FreyaJitCodegen *gen,
                                                uint64_t value) {
    FREYA_JIT_EMIT(gen, 0x48, 0xb8);
    freya_emit_u64(&gen->code, value);
}

static inline void freya_jit_emit_mov_rcx_imm64(FreyaJitCodegen *gen,
                                                uint64_t value) {
    FREYA_JIT_EMIT(gen, 0x48, 0xb9);
    freya_emit_u64(&gen->code, value);
}

static inline int freya_jit_codegen_init(FreyaJitCodegen *gen,
                                         size_t chunk_count,
                                         size_t function_index) {
    size_t i;
    gen->patches = NULL;
    gen->patch_count = 0;
    gen->patch_capacity = 0;
    gen->function_index = function_index;
    gen->error_function = NULL;
    gen->error_offset = NULL;
    freya_emit_init(&gen->code);
    gen->native_offsets = (int64_t *)malloc(
        (chunk_count + 1) * sizeof *gen->native_offsets);
    if (gen->native_offsets == NULL) {
        return 0;
    }
    for (i = 0; i <= chunk_count; i++) {
        gen->native_offsets[i] = -1;
    }
    return 1;
}

/* Patches every rel32 to its bytecode target's native offset, or to
   the epilogue for SIZE_MAX targets. */
static inline void freya_jit_codegen_patch(FreyaJitCodegen *gen,
                                           size_t epilogue) {
    size_t i;
    for (i = 0; i < gen->patch_count; i++) {
        size_t target = gen->patches[i].target_bc == SIZE_MAX
                            ? epilogue
                            : (size_t)gen->native_offsets
                                  [gen->patches[i].target_bc];
        if (gen->patches[i].kind == 1) {
            /* ARM64 b: imm26 counts instructions from the branch. */
            size_t pos = gen->patches[i].pos;
            int64_t delta =
                ((int64_t)target - (int64_t)pos) / 4;
            uint32_t word = 0;
            int byte;
            for (byte = 0; byte < 4; byte++) {
                word |= (uint32_t)gen->code.bytes[pos + (size_t)byte]
                        << (byte * 8);
            }
            word = (word & UINT32_C(0xfc000000)) |
                   ((uint32_t)delta & UINT32_C(0x03ffffff));
            for (byte = 0; byte < 4; byte++) {
                gen->code.bytes[pos + (size_t)byte] =
                    (uint8_t)(word >> (byte * 8));
            }
        } else {
            freya_emit_patch_rel32(&gen->code, gen->patches[i].pos,
                                   target);
        }
    }
}

/* Picks up to three scalar locals to hold in callee-saved
   registers for the whole native frame: the slots with the most
   load/store/increment instructions (ties go to the lower slot).
   Fills slot_reg[slot] with a register number 0..2 or -1 and
   returns how many registers are used. A register local never
   touches its memory slot, which is safe because scalar frames
   hold no heap references and nothing outside the frame can
   observe its locals. */
static inline size_t freya_jit_hot_locals(const FreyaChunk *chunk,
                                          size_t max_locals,
                                          int16_t *slot_reg) {
    size_t counts[4096];
    size_t used = 0;
    size_t ip = 0;
    size_t i;
    for (i = 0; i < max_locals; i++) {
        slot_reg[i] = -1;
    }
    if (max_locals > 4096) {
        return 0; /* eligibility already bounds frames below this */
    }
    memset(counts, 0, max_locals * sizeof *counts);
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        if (opcode == FREYA_OPCODE_LOAD_LOCAL ||
            opcode == FREYA_OPCODE_STORE_LOCAL ||
            opcode == FREYA_OPCODE_INC_LOCAL) {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            if (slot < max_locals) {
                counts[slot]++;
            }
        }
        ip += freya_bytecode_instruction_length(chunk, ip);
    }
    while (used < 3) {
        size_t best = max_locals;
        for (i = 0; i < max_locals; i++) {
            if (slot_reg[i] < 0 && counts[i] > 0 &&
                (best == max_locals || counts[i] > counts[best])) {
                best = i;
            }
        }
        if (best == max_locals) {
            break;
        }
        slot_reg[best] = (int16_t)used;
        used++;
    }
    return used;
}

/* Marks every bytecode offset that is a jump target. Peephole
   fusions that consume following instructions are only valid when
   none of the consumed offsets is marked: landing there must see
   the operand stack the unfused sequence would have built. */
static inline void freya_jit_jump_targets(const FreyaChunk *chunk,
                                          uint8_t *is_target) {
    size_t ip = 0;
    memset(is_target, 0, chunk->count);
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        if (opcode == FREYA_OPCODE_JUMP ||
            opcode == FREYA_OPCODE_JUMP_IF_FALSE ||
            opcode == FREYA_OPCODE_JUMP_IF_FALSE_KEEP ||
            opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP) {
            int64_t target =
                (int64_t)ip + 5 + freya_jit_read_i32(chunk, ip + 1);
            if (target >= 0 && target < (int64_t)chunk->count) {
                is_target[target] = 1;
            }
        }
        if ((FreyaOpcode)chunk->code[ip] == FREYA_OPCODE_YIELD &&
            ip + 1 < chunk->count) {
            /* A generator resume enters at the instruction after
               YIELD, so it is an entry target exactly like a jump
               target: peephole fusions must not consume it as a
               non-first instruction. */
            is_target[ip + 1] = 1;
        }
        ip += freya_bytecode_instruction_length(chunk, ip);
    }
}

/* Marks every loop head: the target of a backward jump. These
   are the on-stack replacement entry points, so both paths emit
   a resume dispatch comparing against exactly this set (the
   general path also dispatches to post-YIELD offsets for
   generators). A backward jump is a jump instruction whose
   signed offset, relative to the next instruction, is negative;
   the target is then an earlier instruction boundary, which
   eligibility has already proven. */
static inline void freya_jit_back_edge_targets(
    const FreyaChunk *chunk, uint8_t *is_head) {
    size_t ip = 0;
    memset(is_head, 0, chunk->count);
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        if (opcode == FREYA_OPCODE_JUMP ||
            opcode == FREYA_OPCODE_JUMP_IF_FALSE ||
            opcode == FREYA_OPCODE_JUMP_IF_FALSE_KEEP ||
            opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP) {
            int32_t jump = freya_jit_read_i32(chunk, ip + 1);
            if (jump < 0) {
                int64_t target = (int64_t)ip + 5 + jump;
                if (target >= 0 && target < (int64_t)chunk->count) {
                    is_head[target] = 1;
                }
            }
        }
        ip += freya_bytecode_instruction_length(chunk, ip);
    }
}

static inline void freya_jit_codegen_free(FreyaJitCodegen *gen) {
    freya_emit_free(&gen->code);
    free(gen->patches);
    free(gen->native_offsets);
}

#endif
