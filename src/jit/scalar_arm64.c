#include "freya/jit.h"

#include <stdlib.h>
#include <string.h>

#include "jit/arm64.h"
#include "jit/emit_state.h"
#include "jit/internal.h"

/* Baseline scalar template emission for ARM64, mirroring the
   x86-64 scalar emitter in jit.c instruction for instruction.
   Registers: x19 = JIT context, x20 = operand-stack top pointer,
   x21 = locals base, x22/x23/x24 = the three hottest locals for
   the whole frame (see freya_jit_hot_locals); x9/x10/x11 and
   d0/d1 are scratch. Locals and operand slots are 8-byte scalar
   bit patterns in the native frame below the saved registers. The entry
   signature (context, argument array) arrives in x0/x1 and the
   result returns in x0 on AAPCS64 (Linux, macOS) and the Windows
   ARM64 ABI alike; helper calls pass five arguments in x0-x4. */

#if FREYA_JIT_ARM64

typedef FreyaJitEmit Gen;

#define CTX 19
#define TOP 20
#define LOCALS 21
#define SP 31

static void push_reg(Gen *gen, int reg) {
    freya_a64_str_post(gen, reg, TOP, 8);
}

static void pop_reg(Gen *gen, int reg) {
    freya_a64_ldr_pre(gen, reg, TOP, -8);
}

static void emit_error_stub(Gen *gen, FreyaJitError error,
                            size_t bc_offset) {
    uint32_t error_function;
    uint32_t error_offset;
    freya_jit_error_site(gen, bc_offset, &error_function,
                         &error_offset);
    freya_a64_mov_imm32(gen, 10, error_function);
    freya_a64_str_w(gen, 10, CTX, 12);
    freya_a64_mov_imm32(gen, 10, error_offset);
    freya_a64_str_w(gen, 10, CTX, 16);
    freya_a64_mov_imm32(gen, 10, (uint32_t)error);
    freya_a64_str_w(gen, 10, CTX, 8);
    freya_a64_mov_imm64(gen, 0, 0);
    freya_a64_b_to(gen, SIZE_MAX);
}

/* Conditional branch to an error stub placed after a jump over
   it. The condition flags must already be set. */
static void emit_cond_error(Gen *gen, int cond, FreyaJitError error,
                            size_t bc_offset) {
    size_t cond_pos = freya_a64_b_cond(gen, cond);
    size_t over_pos = freya_a64_b_local(gen);
    freya_a64_patch_here(gen, cond_pos);
    emit_error_stub(gen, error, bc_offset);
    freya_a64_patch_here(gen, over_pos);
}


/* Peephole fusions, mirroring the x86-64 scalar emitter: each
   consumes following instructions only when none of them is a
   jump target, and diagnostics keep the fused operation offset. */
static void consume_next(Gen *gen, const FreyaChunk *chunk,
                         size_t *ip) {
    gen->native_offsets[*ip] = (int64_t)gen->code.count;
    *ip += freya_bytecode_instruction_length(chunk, *ip);
}

static int next_is(const FreyaChunk *chunk, size_t ip,
                   const uint8_t *is_target, FreyaOpcode opcode) {
    return ip < chunk->count && !is_target[ip] &&
           (FreyaOpcode)chunk->code[ip] == opcode;
}

/* The result is in x9: store it directly when a STORE_LOCAL or
   RETURN follows, instead of pushing and popping it. */
static void emit_result(Gen *gen, const FreyaChunk *chunk, size_t *ip,
                        const uint8_t *is_target,
                        const int16_t *slot_reg) {
    if (next_is(chunk, *ip, is_target, FREYA_OPCODE_STORE_LOCAL)) {
        uint16_t slot = freya_jit_read_u16(chunk, *ip + 1);
        consume_next(gen, chunk, ip);
        if (slot_reg[slot] >= 0) {
            freya_a64_mov_reg(gen, 22 + slot_reg[slot], 9);
        } else {
            freya_a64_str(gen, 9, LOCALS, (uint32_t)slot * 8);
        }
    } else if (next_is(chunk, *ip, is_target, FREYA_OPCODE_RETURN)) {
        consume_next(gen, chunk, ip);
        freya_a64_mov_reg(gen, 0, 9);
        freya_a64_b_to(gen, SIZE_MAX);
    } else {
        push_reg(gen, 9);
    }
}

static int integer_compare_cond(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_EQ_BOOLEAN: return FREYA_A64_EQ;
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_NE_BOOLEAN: return FREYA_A64_NE;
    case FREYA_OPCODE_LT_INTEGER: return FREYA_A64_LT;
    case FREYA_OPCODE_LE_INTEGER: return FREYA_A64_LE;
    case FREYA_OPCODE_GT_INTEGER: return FREYA_A64_GT;
    default: return FREYA_A64_GE;
    }
}

/* Branch to a bytecode target when the condition is false. */
static void emit_branch_if_false(Gen *gen, int cond, size_t target) {
    size_t over_pos = freya_a64_b_cond(gen, cond);
    freya_a64_b_to(gen, target);
    freya_a64_patch_here(gen, over_pos);
}

static void emit_cmp_const(Gen *gen, int reg, int64_t bits) {
    if (bits >= 0 && bits <= 4095) {
        freya_a64_cmp_imm(gen, reg, (uint32_t)bits);
    } else if (bits < 0 && bits >= -4095) {
        freya_a64_cmn_imm(gen, reg, (uint32_t)-bits);
    } else {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_cmp_reg(gen, reg, 10);
    }
}

/* CONST k; binary-op with k in int32 range, plus a following
   JUMP_IF_FALSE after a comparison. Returns 1 when fused. */
static int try_const_fusion(Gen *gen, const FreyaChunk *chunk,
                            size_t *ip, const uint8_t *is_target,
                            const int16_t *slot_reg,
                            FreyaValue constant) {
    int64_t bits = freya_jit_value_bits(constant);
    size_t op_offset = *ip;
    FreyaOpcode opcode;
    if ((constant.kind != FREYA_TYPE_INTEGER &&
         constant.kind != FREYA_TYPE_BOOLEAN) ||
        bits < INT32_MIN || bits > INT32_MAX ||
        *ip >= chunk->count || is_target[*ip]) {
        return 0;
    }
    opcode = (FreyaOpcode)chunk->code[*ip];
    if (freya_jit_is_integer_compare(opcode) &&
        ((constant.kind == FREYA_TYPE_BOOLEAN) ==
         (opcode == FREYA_OPCODE_EQ_BOOLEAN ||
          opcode == FREYA_OPCODE_NE_BOOLEAN))) {
        consume_next(gen, chunk, ip);
        pop_reg(gen, 9);
        emit_cmp_const(gen, 9, bits);
        if (next_is(chunk, *ip, is_target,
                    FREYA_OPCODE_JUMP_IF_FALSE)) {
            int64_t target = (int64_t)*ip + 5 +
                             freya_jit_read_i32(chunk, *ip + 1);
            consume_next(gen, chunk, ip);
            emit_branch_if_false(gen, integer_compare_cond(opcode),
                                 (size_t)target);
        } else {
            freya_a64_cset(gen, 9, integer_compare_cond(opcode));
            emit_result(gen, chunk, ip, is_target, slot_reg);
        }
        return 1;
    }
    if (constant.kind != FREYA_TYPE_INTEGER) {
        return 0;
    }
    switch (opcode) {
    case FREYA_OPCODE_ADD_INTEGER:
    case FREYA_OPCODE_SUB_INTEGER: {
        int subtract = opcode == FREYA_OPCODE_SUB_INTEGER;
        consume_next(gen, chunk, ip);
        pop_reg(gen, 9);
        if (bits >= 0 && bits <= 4095) {
            if (subtract) {
                freya_a64_subs_imm(gen, 9, 9, (uint32_t)bits);
            } else {
                freya_a64_adds_imm(gen, 9, 9, (uint32_t)bits);
            }
        } else if (bits < 0 && bits >= -4095) {
            if (subtract) {
                freya_a64_adds_imm(gen, 9, 9, (uint32_t)-bits);
            } else {
                freya_a64_subs_imm(gen, 9, 9, (uint32_t)-bits);
            }
        } else {
            freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
            freya_a64_alu_reg(gen,
                              subtract ? FREYA_A64_SUBS
                                       : FREYA_A64_ADDS,
                              9, 9, 10);
        }
        emit_cond_error(gen, FREYA_A64_VS, FREYA_JIT_ERROR_OVERFLOW,
                        op_offset);
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    }
    case FREYA_OPCODE_MUL_INTEGER:
        consume_next(gen, chunk, ip);
        pop_reg(gen, 9);
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen, FREYA_A64_MUL, 12, 9, 10);
        freya_a64_alu_reg(gen, FREYA_A64_SMULH, 11, 9, 10);
        freya_a64_cmp_asr(gen, 11, 12, 63);
        emit_cond_error(gen, FREYA_A64_NE, FREYA_JIT_ERROR_OVERFLOW,
                        op_offset);
        freya_a64_mov_reg(gen, 9, 12);
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    case FREYA_OPCODE_BIT_AND_INTEGER:
    case FREYA_OPCODE_BIT_OR_INTEGER:
    case FREYA_OPCODE_BIT_XOR_INTEGER:
        consume_next(gen, chunk, ip);
        pop_reg(gen, 9);
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen,
                          opcode == FREYA_OPCODE_BIT_AND_INTEGER
                              ? FREYA_A64_AND
                              : opcode == FREYA_OPCODE_BIT_OR_INTEGER
                                    ? FREYA_A64_ORR
                                    : FREYA_A64_EOR,
                          9, 9, 10);
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    case FREYA_OPCODE_DIV_INTEGER:
    case FREYA_OPCODE_MOD_INTEGER:
        if (bits == 0 || bits == -1) {
            return 0;
        }
        consume_next(gen, chunk, ip);
        pop_reg(gen, 9);
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        if (opcode == FREYA_OPCODE_DIV_INTEGER) {
            freya_a64_alu_reg(gen, FREYA_A64_SDIV, 9, 9, 10);
        } else {
            freya_a64_alu_reg(gen, FREYA_A64_SDIV, 11, 9, 10);
            freya_a64_msub(gen, 9, 11, 10, 9);
        }
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    case FREYA_OPCODE_SHL_INTEGER:
    case FREYA_OPCODE_SHR_INTEGER:
        consume_next(gen, chunk, ip);
        if (bits < 0 || bits >= 64) {
            emit_error_stub(gen, FREYA_JIT_ERROR_SHIFT, op_offset);
            return 1;
        }
        pop_reg(gen, 9);
        if (opcode == FREYA_OPCODE_SHL_INTEGER) {
            freya_a64_lsl_imm(gen, 9, 9, (int)bits);
        } else {
            freya_a64_asr_imm(gen, 9, 9, (int)bits);
        }
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    default:
        return 0;
    }
}

/* LOAD_LOCAL x; CONST k; ADD/SUB/MUL; STORE_LOCAL x with x in a
   hot register: update the register in place. */
static int try_hot_update(Gen *gen, const FreyaChunk *chunk,
                          size_t *ip, const uint8_t *is_target,
                          const int16_t *slot_reg, uint16_t slot) {
    size_t op_offset;
    FreyaValue constant;
    int64_t bits;
    FreyaOpcode opcode;
    int reg;
    if (slot_reg[slot] < 0 ||
        !next_is(chunk, *ip, is_target, FREYA_OPCODE_CONST)) {
        return 0;
    }
    reg = 22 + slot_reg[slot];
    constant = chunk->constants[freya_jit_read_u16(chunk, *ip + 1)];
    bits = freya_jit_value_bits(constant);
    if (constant.kind != FREYA_TYPE_INTEGER || bits < INT32_MIN ||
        bits > INT32_MAX) {
        return 0;
    }
    op_offset = *ip + 3;
    if (op_offset >= chunk->count || is_target[op_offset]) {
        return 0;
    }
    opcode = (FreyaOpcode)chunk->code[op_offset];
    if (opcode != FREYA_OPCODE_ADD_INTEGER &&
        opcode != FREYA_OPCODE_SUB_INTEGER &&
        opcode != FREYA_OPCODE_MUL_INTEGER) {
        return 0;
    }
    if (!next_is(chunk, op_offset + 1, is_target,
                 FREYA_OPCODE_STORE_LOCAL) ||
        freya_jit_read_u16(chunk, op_offset + 2) != slot) {
        return 0;
    }
    consume_next(gen, chunk, ip);
    consume_next(gen, chunk, ip);
    consume_next(gen, chunk, ip);
    if (opcode == FREYA_OPCODE_MUL_INTEGER) {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen, FREYA_A64_MUL, 12, reg, 10);
        freya_a64_alu_reg(gen, FREYA_A64_SMULH, 11, reg, 10);
        freya_a64_cmp_asr(gen, 11, 12, 63);
        emit_cond_error(gen, FREYA_A64_NE, FREYA_JIT_ERROR_OVERFLOW,
                        op_offset);
        freya_a64_mov_reg(gen, reg, 12);
        return 1;
    }
    if (bits >= 0 && bits <= 4095) {
        if (opcode == FREYA_OPCODE_SUB_INTEGER) {
            freya_a64_subs_imm(gen, reg, reg, (uint32_t)bits);
        } else {
            freya_a64_adds_imm(gen, reg, reg, (uint32_t)bits);
        }
    } else if (bits < 0 && bits >= -4095) {
        if (opcode == FREYA_OPCODE_SUB_INTEGER) {
            freya_a64_adds_imm(gen, reg, reg, (uint32_t)-bits);
        } else {
            freya_a64_subs_imm(gen, reg, reg, (uint32_t)-bits);
        }
    } else {
        freya_a64_mov_imm64(gen, 10, (uint64_t)bits);
        freya_a64_alu_reg(gen,
                          opcode == FREYA_OPCODE_SUB_INTEGER
                              ? FREYA_A64_SUBS
                              : FREYA_A64_ADDS,
                          reg, reg, 10);
    }
    emit_cond_error(gen, FREYA_A64_VS, FREYA_JIT_ERROR_OVERFLOW,
                    op_offset);
    return 1;
}

/* OSR entry block, mirroring emit_osr_entry in jit.c: the
   context osr_offset selector (loop head plus one, at offset 48)
   is nonzero and x1 points at every local slot followed by the
   operand-stack slots at the loop head. The selector is cleared
   before anything can call out. Each loop head gets a dispatch
   comparison and a stub copying the operand slots at that
   head's proven depth, then branching to the head. A selector
   matching no head cannot occur; it falls through to offset 0. */
static int emit_osr_entry(Gen *gen,
                          const FreyaCompiledFunction *function,
                          const FreyaChunk *chunk,
                          const int16_t *slot_reg,
                          const int32_t *depths) {
    uint8_t *is_head =
        (uint8_t *)malloc(chunk->count == 0 ? 1 : chunk->count);
    size_t *stub_patches;
    size_t head_count = 0;
    size_t scan;
    size_t i;
    if (is_head == NULL) {
        return 0;
    }
    freya_jit_back_edge_targets(chunk, is_head);
    for (scan = 0; scan < chunk->count; scan++) {
        if (is_head[scan]) {
            head_count++;
        }
    }
    stub_patches = (size_t *)malloc(
        (head_count == 0 ? 1 : head_count) * sizeof *stub_patches);
    if (stub_patches == NULL) {
        free(is_head);
        return 0;
    }
    freya_a64_ldr(gen, 10, CTX, 48);
    freya_a64_str(gen, 31, CTX, 48); /* clear the selector */
    for (i = 0; i < function->max_locals; i++) {
        freya_a64_ldr(gen, 9, 1, (uint32_t)(i * 8));
        if (slot_reg[i] >= 0) {
            freya_a64_mov_reg(gen, 22 + slot_reg[i], 9);
        } else {
            freya_a64_str(gen, 9, LOCALS, (uint32_t)(i * 8));
        }
    }
    freya_a64_add_imm(gen, TOP, LOCALS, function->max_locals * 8, 9);
    head_count = 0;
    for (scan = 0; scan < chunk->count; scan++) {
        if (!is_head[scan]) {
            continue;
        }
        freya_a64_mov_imm64(gen, 11, scan + 1);
        freya_a64_cmp_reg(gen, 10, 11);
        stub_patches[head_count++] =
            freya_a64_b_cond(gen, FREYA_A64_EQ);
    }
    freya_a64_b_to(gen, 0); /* unreachable selector */
    head_count = 0;
    for (scan = 0; scan < chunk->count; scan++) {
        long depth;
        long j;
        if (!is_head[scan]) {
            continue;
        }
        freya_a64_patch_here(gen, stub_patches[head_count++]);
        depth = depths[scan] < 0 ? 0 : depths[scan];
        for (j = 0; j < depth; j++) {
            freya_a64_ldr(
                gen, 9, 1,
                (uint32_t)((function->max_locals + (size_t)j) * 8));
            freya_a64_str(gen, 9, TOP, (uint32_t)(j * 8));
        }
        if (depth > 0) {
            freya_a64_add_imm(gen, TOP, TOP, (uint64_t)depth * 8, 11);
        }
        freya_a64_b_to(gen, scan);
    }
    free(stub_patches);
    free(is_head);
    return 1;
}

FreyaJitCode *freya_jit_compile_scalar_arm64(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const FreyaJitInlined *inlined,
    const int32_t *osr_depths) {
    const FreyaCompiledFunction *function =
        inlined != NULL ? &inlined->function
                        : &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    Gen gen;
    size_t frame_bytes;
    size_t ip = 0;
    size_t i;
    size_t osr_patch = 0; /* cbnz to the OSR entry, if emitted */
    FreyaJitCode *code;
    uint8_t *is_target;
    uint8_t *builtin_kinds;
    int16_t *slot_reg = (int16_t *)malloc(
        (function->max_locals == 0 ? 1 : function->max_locals) *
        sizeof *slot_reg);
    if (slot_reg == NULL) {
        return NULL;
    }
    freya_jit_hot_locals(chunk, function->max_locals, slot_reg);
    is_target = (uint8_t *)malloc(chunk->count == 0 ? 1 : chunk->count);
    if (is_target == NULL) {
        free(slot_reg);
        return NULL;
    }
    freya_jit_jump_targets(chunk, is_target);
    if (!freya_jit_emit_init(&gen, chunk->count, function_index)) {
        free(slot_reg);
        free(is_target);
        return NULL;
    }
    if (inlined != NULL) {
        gen.error_function = inlined->error_function;
        gen.error_offset = inlined->error_offset;
        max_stack = inlined->max_stack;
    }
    /* The proven operand kind at every scalar builtin in the
       chunk being emitted, inlined callees included; a chunk
       whose kinds cannot be proven here declines and the
       caller retries without inlining, mirroring jit.c. */
    builtin_kinds =
        (uint8_t *)malloc(chunk->count == 0 ? 1 : chunk->count);
    if (builtin_kinds == NULL ||
        !freya_jit_scalar_builtin_kinds(
            program, function,
            inlined != NULL ? inlined->inline_check : NULL,
            max_stack, builtin_kinds)) {
        free(builtin_kinds);
        freya_jit_emit_free(&gen);
        free(slot_reg);
        free(is_target);
        return NULL;
    }
    /* Saved registers (64 bytes), then locals, then operand
       slots; the whole frame keeps sp 16-byte aligned. */
    frame_bytes = 64 + (function->max_locals + max_stack) * 8;
    frame_bytes = (frame_bytes + 15) & ~(size_t)15;
    /* Saves in reverse epilogue order, as in general_arm64.c,
       for exact partial-prologue Windows unwind. */
    freya_a64_sub_imm(&gen, SP, SP, frame_bytes, 9);
    freya_a64_stp(&gen, 23, 24, SP, 48);
    freya_a64_stp(&gen, 21, 22, SP, 32);
    freya_a64_stp(&gen, 19, 20, SP, 16);
    freya_a64_stp(&gen, 29, 30, SP, 0);
    freya_a64_mov_reg(&gen, CTX, 0);
    freya_a64_add_imm(&gen, LOCALS, SP, 64, 9);
    if (osr_depths != NULL && chunk->count > 0) {
        /* OSR selector: nonzero enters at a loop head through
           the emit_osr_entry block after the ordinary
           initialization; zero is an ordinary call. */
        freya_a64_ldr(&gen, 9, CTX, 48);
        osr_patch = freya_a64_cbnz(&gen, 9);
    }
    for (i = 0; i < function->arity; i++) {
        freya_a64_ldr(&gen, 9, 1, (uint32_t)(i * 8));
        if (slot_reg[i] >= 0) {
            freya_a64_mov_reg(&gen, 22 + slot_reg[i], 9);
        } else {
            freya_a64_str(&gen, 9, LOCALS, (uint32_t)(i * 8));
        }
    }
    for (i = function->arity; i < function->max_locals; i++) {
        if (slot_reg[i] >= 0) {
            freya_a64_mov_reg(&gen, 22 + slot_reg[i], 31);
        } else {
            freya_a64_str(&gen, 31, LOCALS, (uint32_t)(i * 8));
        }
    }
    freya_a64_add_imm(&gen, TOP, LOCALS, function->max_locals * 8, 9);
    if (osr_depths != NULL && chunk->count > 0) {
        size_t body_patch = freya_a64_b_local(&gen);
        freya_a64_patch_here(&gen, osr_patch);
        if (!emit_osr_entry(&gen, function, chunk, slot_reg,
                            osr_depths)) {
            freya_jit_emit_free(&gen);
            free(builtin_kinds);
            free(slot_reg);
            free(is_target);
            return NULL;
        }
        freya_a64_patch_here(&gen, body_patch);
    }

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t offset = ip;
        gen.native_offsets[ip] = (int64_t)gen.code.count;
        ip += freya_bytecode_instruction_length(chunk, ip);
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            FreyaValue constant =
                chunk->constants[freya_jit_read_u16(chunk, offset + 1)];
            if (try_const_fusion(&gen, chunk, &ip, is_target,
                                 slot_reg, constant)) {
                break;
            }
            freya_a64_mov_imm64(
                &gen, 9, (uint64_t)freya_jit_value_bits(constant));
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_FALSE:
            freya_a64_mov_imm64(&gen, 9, 0);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_TRUE:
            freya_a64_mov_imm64(&gen, 9, 1);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (try_hot_update(&gen, chunk, &ip, is_target,
                               slot_reg, slot)) {
                break;
            }
            if (slot_reg[slot] >= 0) {
                freya_a64_mov_reg(&gen, 9, 22 + slot_reg[slot]);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else {
                freya_a64_ldr(&gen, 9, LOCALS, (uint32_t)slot * 8);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            }
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (slot_reg[slot] >= 0) {
                pop_reg(&gen, 22 + slot_reg[slot]);
            } else {
                pop_reg(&gen, 9);
                freya_a64_str(&gen, 9, LOCALS, (uint32_t)slot * 8);
            }
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL:
            break; /* scalar locals own nothing */
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (slot_reg[slot] >= 0) {
                int reg = 22 + slot_reg[slot];
                freya_a64_add_imm(&gen, reg, reg, 1, 11);
            } else {
                uint32_t disp = (uint32_t)slot * 8;
                freya_a64_ldr(&gen, 9, LOCALS, disp);
                freya_a64_add_imm(&gen, 9, 9, 1, 11);
                freya_a64_str(&gen, 9, LOCALS, disp);
            }
            break;
        }
        case FREYA_OPCODE_POP:
            freya_a64_sub_imm(&gen, TOP, TOP, 8, 9);
            break;
        case FREYA_OPCODE_DUP:
            freya_a64_ldur(&gen, 9, TOP, -8);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_MUL_INTEGER:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            if (opcode == FREYA_OPCODE_MUL_INTEGER) {
                freya_a64_alu_reg(&gen, FREYA_A64_MUL, 12, 9, 10);
                freya_a64_alu_reg(&gen, FREYA_A64_SMULH, 11, 9, 10);
                /* Overflow unless the high half is the sign
                   extension of the low half. */
                freya_a64_cmp_asr(&gen, 11, 12, 63);
                emit_cond_error(&gen, FREYA_A64_NE,
                                FREYA_JIT_ERROR_OVERFLOW, offset);
                freya_a64_mov_reg(&gen, 9, 12);
            } else {
                freya_a64_alu_reg(&gen,
                                  opcode == FREYA_OPCODE_ADD_INTEGER
                                      ? FREYA_A64_ADDS
                                      : FREYA_A64_SUBS,
                                  9, 9, 10);
                emit_cond_error(&gen, FREYA_A64_VS,
                                FREYA_JIT_ERROR_OVERFLOW, offset);
            }
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_fmov_d_x(&gen, 1, 10);
            freya_a64_fmov_d_x(&gen, 0, 9);
            if (opcode == FREYA_OPCODE_DIV_FLOAT) {
                /* fcmp against zero: EQ for +-0.0, unordered for
                   NaN, so only a true zero divisor errors. */
                freya_a64_fcmp_zero(&gen, 1);
                emit_cond_error(&gen, FREYA_A64_EQ,
                                FREYA_JIT_ERROR_DIVISION_BY_ZERO,
                                offset);
            }
            freya_a64_falu(&gen,
                           opcode == FREYA_OPCODE_ADD_FLOAT
                               ? FREYA_A64_FADD
                               : opcode == FREYA_OPCODE_SUB_FLOAT
                                     ? FREYA_A64_FSUB
                                     : opcode == FREYA_OPCODE_MUL_FLOAT
                                           ? FREYA_A64_FMUL
                                           : FREYA_A64_FDIV,
                           0, 0, 1);
            freya_a64_fmov_x_d(&gen, 9, 0);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_MOD_INTEGER: {
            size_t ok1;
            size_t ok2;
            size_t done_pos = 0;
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_cmp_imm(&gen, 10, 0);
            emit_cond_error(&gen, FREYA_A64_EQ,
                            opcode == FREYA_OPCODE_DIV_INTEGER
                                ? FREYA_JIT_ERROR_DIVISION_BY_ZERO
                                : FREYA_JIT_ERROR_MODULO_BY_ZERO,
                            offset);
            freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
            freya_a64_cmp_reg(&gen, 9, 11);
            ok1 = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_cmn_imm(&gen, 10, 1); /* cmp x10, #-1 */
            ok2 = freya_a64_b_cond(&gen, FREYA_A64_NE);
            if (opcode == FREYA_OPCODE_DIV_INTEGER) {
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                offset);
            } else {
                freya_a64_mov_imm64(&gen, 9, 0);
                done_pos = freya_a64_b_local(&gen);
            }
            freya_a64_patch_here(&gen, ok1);
            freya_a64_patch_here(&gen, ok2);
            if (opcode == FREYA_OPCODE_DIV_INTEGER) {
                freya_a64_alu_reg(&gen, FREYA_A64_SDIV, 9, 9, 10);
            } else {
                freya_a64_alu_reg(&gen, FREYA_A64_SDIV, 11, 9, 10);
                freya_a64_msub(&gen, 9, 11, 10, 9);
                freya_a64_patch_here(&gen, done_pos);
            }
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_NEG_INTEGER: {
            size_t ok;
            pop_reg(&gen, 9);
            freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
            freya_a64_cmp_reg(&gen, 9, 11);
            ok = freya_a64_b_cond(&gen, FREYA_A64_NE);
            emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW, offset);
            freya_a64_patch_here(&gen, ok);
            freya_a64_alu_reg(&gen, FREYA_A64_SUB, 9, 31, 9);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_alu_reg(&gen,
                              opcode == FREYA_OPCODE_BIT_AND_INTEGER
                                  ? FREYA_A64_AND
                                  : opcode == FREYA_OPCODE_BIT_OR_INTEGER
                                        ? FREYA_A64_ORR
                                        : FREYA_A64_EOR,
                              9, 9, 10);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_cmp_imm(&gen, 10, 64);
            emit_cond_error(&gen, FREYA_A64_HS, FREYA_JIT_ERROR_SHIFT,
                            offset);
            freya_a64_alu_reg(&gen,
                              opcode == FREYA_OPCODE_SHL_INTEGER
                                  ? FREYA_A64_LSLV
                                  : FREYA_A64_ASRV,
                              9, 9, 10);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_BIT_NOT_INTEGER:
            pop_reg(&gen, 9);
            freya_a64_alu_reg(&gen, FREYA_A64_ORN, 9, 31, 9);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_NEG_FLOAT:
            pop_reg(&gen, 9);
            freya_a64_mov_imm64(&gen, 10,
                                UINT64_C(0x8000000000000000));
            freya_a64_alu_reg(&gen, FREYA_A64_EOR, 9, 9, 10);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_NOT:
            pop_reg(&gen, 9);
            freya_a64_cmp_imm(&gen, 9, 0);
            freya_a64_cset(&gen, 9, FREYA_A64_EQ);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_EQ_INTEGER:
        case FREYA_OPCODE_NE_INTEGER:
        case FREYA_OPCODE_LT_INTEGER:
        case FREYA_OPCODE_LE_INTEGER:
        case FREYA_OPCODE_GT_INTEGER:
        case FREYA_OPCODE_GE_INTEGER:
        case FREYA_OPCODE_EQ_BOOLEAN:
        case FREYA_OPCODE_NE_BOOLEAN: {
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_cmp_reg(&gen, 9, 10);
            if (next_is(chunk, ip, is_target,
                        FREYA_OPCODE_JUMP_IF_FALSE)) {
                int64_t target = (int64_t)ip + 5 +
                                 freya_jit_read_i32(chunk, ip + 1);
                consume_next(&gen, chunk, &ip);
                emit_branch_if_false(&gen, integer_compare_cond(opcode),
                                     (size_t)target);
                break;
            }
            freya_a64_cset(&gen, 9, integer_compare_cond(opcode));
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT: {
            /* fcmp flags make unordered (NaN) read as N=0,Z=0,
               C=1,V=1, so LT/LE use the unsigned LO/LS forms and
               GT/GE the signed forms; every comparison is then
               false for NaN except NE. */
            int cond = FREYA_A64_EQ;
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_fmov_d_x(&gen, 1, 10);
            freya_a64_fmov_d_x(&gen, 0, 9);
            freya_a64_fcmp(&gen, 0, 1);
            if (next_is(chunk, ip, is_target,
                        FREYA_OPCODE_JUMP_IF_FALSE)) {
                int64_t target = (int64_t)ip + 5 +
                                 freya_jit_read_i32(chunk, ip + 1);
                int jump_cond = FREYA_A64_GE;
                consume_next(&gen, chunk, &ip);
                switch (opcode) {
                case FREYA_OPCODE_EQ_FLOAT: jump_cond = FREYA_A64_EQ; break;
                case FREYA_OPCODE_NE_FLOAT: jump_cond = FREYA_A64_NE; break;
                case FREYA_OPCODE_LT_FLOAT: jump_cond = FREYA_A64_LO; break;
                case FREYA_OPCODE_LE_FLOAT: jump_cond = FREYA_A64_LS; break;
                case FREYA_OPCODE_GT_FLOAT: jump_cond = FREYA_A64_GT; break;
                default: jump_cond = FREYA_A64_GE; break;
                }
                emit_branch_if_false(&gen, jump_cond, (size_t)target);
                break;
            }
            switch (opcode) {
            case FREYA_OPCODE_EQ_FLOAT: cond = FREYA_A64_EQ; break;
            case FREYA_OPCODE_NE_FLOAT: cond = FREYA_A64_NE; break;
            case FREYA_OPCODE_LT_FLOAT: cond = FREYA_A64_LO; break;
            case FREYA_OPCODE_LE_FLOAT: cond = FREYA_A64_LS; break;
            case FREYA_OPCODE_GT_FLOAT: cond = FREYA_A64_GT; break;
            default: cond = FREYA_A64_GE; break;
            }
            freya_a64_cset(&gen, 9, cond);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_JUMP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            freya_a64_b_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            size_t skip;
            if (opcode == FREYA_OPCODE_JUMP_IF_FALSE) {
                pop_reg(&gen, 9);
            } else {
                freya_a64_ldur(&gen, 9, TOP, -8);
            }
            skip = opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP
                       ? freya_a64_cbz(&gen, 9)
                       : freya_a64_cbnz(&gen, 9);
            freya_a64_b_to(&gen, (size_t)target);
            freya_a64_patch_here(&gen, skip);
            break;
        }
        case FREYA_OPCODE_CALL: {
            /* Direct call when the callee already compiled to
               scalar native code, mirroring the x86-64 emitter:
               check and account the shared depth limit here and
               propagate a recorded error the same way; other
               callees take the helper. */
            uint16_t callee = freya_jit_read_u16(chunk, offset + 1);
            uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
            size_t fail_pos;
            size_t over_pos;
            size_t helper_pos;
            size_t check_pos;
            size_t skip_pos;
            freya_a64_ldr(&gen, 10, CTX, 24);      /* depth_ptr */
            freya_a64_ldr(&gen, 11, 10, 0);
            freya_a64_cmp_imm(&gen, 11, 256);
            emit_cond_error(&gen, FREYA_A64_HS,
                            FREYA_JIT_ERROR_RECURSION_LIMIT, offset);
            if (inlined != NULL && inlined->inline_check[offset]) {
                /* Inlined leaf callee: depth check only, body
                   follows inline (mirrors the x86-64 emitter). */
                break;
            }
            freya_a64_ldr(&gen, 9, CTX, 32);       /* scalar_entries */
            freya_a64_add_imm(&gen, 9, 9, (uint64_t)callee * 8, 17);
            freya_a64_ldr(&gen, 9, 9, 0);
            helper_pos = freya_a64_cbz(&gen, 9);
            freya_a64_ldr(&gen, 11, 10, 0);
            freya_a64_add_imm(&gen, 11, 11, 1, 17);
            freya_a64_str(&gen, 11, 10, 0);
            freya_a64_ldr(&gen, 11, CTX, 40);      /* jit_calls_ptr */
            skip_pos = freya_a64_cbz(&gen, 11);
            freya_a64_ldr(&gen, 12, 11, 0);
            freya_a64_add_imm(&gen, 12, 12, 1, 17);
            freya_a64_str(&gen, 12, 11, 0);
            freya_a64_patch_here(&gen, skip_pos);
            freya_a64_sub_imm(&gen, 1, TOP, (uint64_t)argc * 8, 17);
            freya_a64_mov_reg(&gen, 0, CTX);
            freya_a64_blr(&gen, 9);
            freya_a64_ldr(&gen, 10, CTX, 24);
            freya_a64_ldr(&gen, 11, 10, 0);
            freya_a64_sub_imm(&gen, 11, 11, 1, 17);
            freya_a64_str(&gen, 11, 10, 0);
            check_pos = freya_a64_b_local(&gen);
            freya_a64_patch_here(&gen, helper_pos);
            freya_a64_sub_imm(&gen, 1, TOP, (uint64_t)argc * 8, 17);
            freya_a64_mov_reg(&gen, 0, CTX);
            freya_a64_mov_imm32(&gen, 2, callee);
            freya_a64_mov_imm32(&gen, 3, (uint32_t)function_index);
            freya_a64_mov_imm32(&gen, 4,
                                gen.error_offset != NULL
                                    ? gen.error_offset[offset]
                                    : (uint32_t)offset);
            freya_a64_mov_imm64(
                &gen, 9, (uint64_t)(uintptr_t)&freya_jit_call_helper);
            freya_a64_blr(&gen, 9);
            freya_a64_patch_here(&gen, check_pos);
            freya_a64_ldr_w(&gen, 10, CTX, 8);
            fail_pos = freya_a64_cbnz_w(&gen, 10);
            if (argc > 0) {
                freya_a64_sub_imm(&gen, TOP, TOP, (uint64_t)argc * 8,
                                  17);
            }
            push_reg(&gen, 0);
            over_pos = freya_a64_b_local(&gen);
            freya_a64_patch_here(&gen, fail_pos);
            freya_a64_mov_imm64(&gen, 0, 0);
            freya_a64_b_to(&gen, SIZE_MAX);
            freya_a64_patch_here(&gen, over_pos);
            break;
        }
        case FREYA_OPCODE_CALL_BUILTIN: {
            /* The scalar builtins eligibility admits, mirroring
               the x86-64 emitter and the VM handler semantics:
               print calls the VM helper on the materialized
               operand, assert tests the boolean bits inline,
               abs of INT64_MIN overflows,
               min and max take the second operand unless the
               first is strictly smaller or greater (a compare
               and select, never fmin or fmax, whose NaN rule
               differs), sqrt of a negative float is a runtime
               error while sqrt of NaN is NaN, and floor and
               ceil are frintm and frintp. */
            FreyaBuiltin builtin =
                (FreyaBuiltin)chunk->code[offset + 1];
            if (builtin == FREYA_BUILTIN_PRINT) {
                uint32_t error_function;
                uint32_t error_offset;
                uint32_t packed =
                    (uint32_t)builtin |
                    ((uint32_t)builtin_kinds[offset] << 8);
                size_t fail_pos;
                size_t over_pos;
                freya_jit_error_site(&gen, offset, &error_function,
                                     &error_offset);
                pop_reg(&gen, 9);
                freya_a64_mov_reg(&gen, 1, 9);
                freya_a64_mov_reg(&gen, 0, CTX);
                freya_a64_mov_imm32(&gen, 2, packed);
                freya_a64_mov_imm32(&gen, 3, error_function);
                freya_a64_mov_imm32(&gen, 4, error_offset);
                freya_a64_mov_imm64(
                    &gen, 9,
                    (uint64_t)(uintptr_t)
                        &freya_jit_scalar_builtin_helper);
                freya_a64_blr(&gen, 9);
                freya_a64_ldr_w(&gen, 10, CTX, 8);
                fail_pos = freya_a64_cbnz_w(&gen, 10);
                freya_a64_mov_imm64(&gen, 9, 0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
                over_pos = freya_a64_b_local(&gen);
                freya_a64_patch_here(&gen, fail_pos);
                freya_a64_mov_imm64(&gen, 0, 0);
                freya_a64_b_to(&gen, SIZE_MAX);
                freya_a64_patch_here(&gen, over_pos);
            } else if (builtin == FREYA_BUILTIN_ASSERT) {
                pop_reg(&gen, 9);
                freya_a64_cmp_imm(&gen, 9, 0);
                emit_cond_error(&gen, FREYA_A64_EQ,
                                FREYA_JIT_ERROR_ASSERTION, offset);
                freya_a64_mov_imm64(&gen, 9, 0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_ABS_INTEGER) {
                size_t ok;
                pop_reg(&gen, 9);
                freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
                freya_a64_cmp_reg(&gen, 9, 11);
                ok = freya_a64_b_cond(&gen, FREYA_A64_NE);
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                offset);
                freya_a64_patch_here(&gen, ok);
                freya_a64_alu_reg(&gen, FREYA_A64_SUB, 10, 31, 9);
                freya_a64_cmp_imm(&gen, 9, 0);
                freya_a64_csel(&gen, 9, 10, 9, FREYA_A64_LT);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_ABS_FLOAT) {
                pop_reg(&gen, 9);
                freya_a64_fmov_d_x(&gen, 0, 9);
                freya_a64_fabs(&gen, 0, 0);
                freya_a64_fmov_x_d(&gen, 9, 0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_MIN_INTEGER ||
                       builtin == FREYA_BUILTIN_MAX_INTEGER) {
                pop_reg(&gen, 10);
                pop_reg(&gen, 9);
                freya_a64_cmp_reg(&gen, 9, 10);
                freya_a64_csel(&gen, 9, 9, 10,
                               builtin == FREYA_BUILTIN_MIN_INTEGER
                                   ? FREYA_A64_LT
                                   : FREYA_A64_GT);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_MIN_FLOAT ||
                       builtin == FREYA_BUILTIN_MAX_FLOAT) {
                pop_reg(&gen, 10);
                pop_reg(&gen, 9);
                freya_a64_fmov_d_x(&gen, 1, 10);
                freya_a64_fmov_d_x(&gen, 0, 9);
                freya_a64_fcmp(&gen, 0, 1);
                /* The unsigned LO form is strict less-than with
                   NaN unordered reading false, and signed GT is
                   false for NaN, so either select keeps the
                   second operand exactly when the VM does. */
                freya_a64_fcsel(&gen, 0, 0, 1,
                                builtin == FREYA_BUILTIN_MIN_FLOAT
                                    ? FREYA_A64_LO
                                    : FREYA_A64_GT);
                freya_a64_fmov_x_d(&gen, 9, 0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_SQRT) {
                size_t ok;
                pop_reg(&gen, 9);
                freya_a64_fmov_d_x(&gen, 0, 9);
                freya_a64_fcmp_zero(&gen, 0);
                ok = freya_a64_b_cond(&gen, FREYA_A64_VS);
                emit_cond_error(&gen, FREYA_A64_MI,
                                FREYA_JIT_ERROR_SQRT_NEGATIVE,
                                offset);
                freya_a64_patch_here(&gen, ok);
                freya_a64_fsqrt(&gen, 0, 0);
                freya_a64_fmov_x_d(&gen, 9, 0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else { /* floor or ceil */
                pop_reg(&gen, 9);
                freya_a64_fmov_d_x(&gen, 0, 9);
                if (builtin == FREYA_BUILTIN_FLOOR) {
                    freya_a64_frintm(&gen, 0, 0);
                } else {
                    freya_a64_frintp(&gen, 0, 0);
                }
                freya_a64_fmov_x_d(&gen, 9, 0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            }
            break;
        }
        case FREYA_OPCODE_RETURN:
            pop_reg(&gen, 0);
            freya_a64_b_to(&gen, SIZE_MAX);
            break;
        default:
            break; /* eligibility proved this unreachable */
        }
    }
    /* Epilogue. */
    {
        size_t epilogue = gen.code.count;
        FreyaJitUnwind unwind;
        freya_a64_ldp(&gen, 29, 30, SP, 0);
        freya_a64_ldp(&gen, 19, 20, SP, 16);
        freya_a64_ldp(&gen, 21, 22, SP, 32);
        freya_a64_ldp(&gen, 23, 24, SP, 48);
        freya_a64_add_imm(&gen, SP, SP, frame_bytes, 9);
        freya_a64_ret(&gen);
        freya_jit_emit_patch(&gen, epilogue);
        unwind.kind = FREYA_JIT_UNWIND_ARM64_SCALAR;
        unwind.frame_bytes = frame_bytes;
        unwind.epilog_offset = epilogue;
        code = freya_jit_code_from_buffer(&gen.code,
                                          FREYA_JIT_SCALAR,
                                          max_stack, unwind);
    }
    freya_jit_emit_free(&gen);
    free(builtin_kinds);
    free(slot_reg);
    free(is_target);
    return code;
}

#endif
