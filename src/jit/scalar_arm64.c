#include "jit/jit.h"

#include <stdlib.h>
#include <string.h>

#include "jit/arm64.h"
#include "jit/codegen.h"
#include "jit/internal.h"

/* Baseline scalar template codegen for ARM64, mirroring the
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

typedef FreyaJitCodegen Gen;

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
    freya_a64_mov_imm32(gen, 10, (uint32_t)gen->function_index);
    freya_a64_str_w(gen, 10, CTX, 12);
    freya_a64_mov_imm32(gen, 10, (uint32_t)bc_offset);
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

FreyaJitCode *freya_jit_compile_scalar_arm64(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack) {
    const FreyaCompiledFunction *function =
        &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    Gen gen;
    size_t frame_bytes;
    size_t ip = 0;
    size_t i;
    FreyaJitCode *code;
    int16_t *slot_reg = (int16_t *)malloc(
        (function->max_locals == 0 ? 1 : function->max_locals) *
        sizeof *slot_reg);
    if (slot_reg == NULL) {
        return NULL;
    }
    freya_jit_hot_locals(chunk, function->max_locals, slot_reg);
    if (!freya_jit_codegen_init(&gen, chunk->count, function_index)) {
        free(slot_reg);
        return NULL;
    }
    /* Saved registers (64 bytes), then locals, then operand
       slots; the whole frame keeps sp 16-byte aligned. */
    frame_bytes = 64 + (function->max_locals + max_stack) * 8;
    frame_bytes = (frame_bytes + 15) & ~(size_t)15;
    freya_a64_sub_imm(&gen, SP, SP, frame_bytes, 9);
    freya_a64_stp(&gen, 29, 30, SP, 0);
    freya_a64_stp(&gen, 19, 20, SP, 16);
    freya_a64_stp(&gen, 21, 22, SP, 32);
    freya_a64_stp(&gen, 23, 24, SP, 48);
    freya_a64_mov_reg(&gen, CTX, 0);
    freya_a64_add_imm(&gen, LOCALS, SP, 64, 9);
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

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t offset = ip;
        gen.native_offsets[ip] = (int64_t)gen.code.count;
        ip += freya_bytecode_instruction_length(chunk, ip);
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            FreyaValue constant =
                chunk->constants[freya_jit_read_u16(chunk, offset + 1)];
            freya_a64_mov_imm64(
                &gen, 9, (uint64_t)freya_jit_value_bits(constant));
            push_reg(&gen, 9);
            break;
        }
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_FALSE:
            push_reg(&gen, 31);
            break;
        case FREYA_OPCODE_TRUE:
            freya_a64_mov_imm64(&gen, 9, 1);
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (slot_reg[slot] >= 0) {
                push_reg(&gen, 22 + slot_reg[slot]);
            } else {
                freya_a64_ldr(&gen, 9, LOCALS, (uint32_t)slot * 8);
                push_reg(&gen, 9);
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
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_ADD_INT:
        case FREYA_OPCODE_SUB_INT:
        case FREYA_OPCODE_MUL_INT:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            if (opcode == FREYA_OPCODE_MUL_INT) {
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
                                  opcode == FREYA_OPCODE_ADD_INT
                                      ? FREYA_A64_ADDS
                                      : FREYA_A64_SUBS,
                                  9, 9, 10);
                emit_cond_error(&gen, FREYA_A64_VS,
                                FREYA_JIT_ERROR_OVERFLOW, offset);
            }
            push_reg(&gen, 9);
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
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_DIV_INT:
        case FREYA_OPCODE_MOD_INT: {
            size_t ok1;
            size_t ok2;
            size_t done_pos = 0;
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_cmp_imm(&gen, 10, 0);
            emit_cond_error(&gen, FREYA_A64_EQ,
                            opcode == FREYA_OPCODE_DIV_INT
                                ? FREYA_JIT_ERROR_DIVISION_BY_ZERO
                                : FREYA_JIT_ERROR_MODULO_BY_ZERO,
                            offset);
            freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
            freya_a64_cmp_reg(&gen, 9, 11);
            ok1 = freya_a64_b_cond(&gen, FREYA_A64_NE);
            freya_a64_cmn_imm(&gen, 10, 1); /* cmp x10, #-1 */
            ok2 = freya_a64_b_cond(&gen, FREYA_A64_NE);
            if (opcode == FREYA_OPCODE_DIV_INT) {
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                offset);
            } else {
                freya_a64_mov_imm64(&gen, 9, 0);
                done_pos = freya_a64_b_local(&gen);
            }
            freya_a64_patch_here(&gen, ok1);
            freya_a64_patch_here(&gen, ok2);
            if (opcode == FREYA_OPCODE_DIV_INT) {
                freya_a64_alu_reg(&gen, FREYA_A64_SDIV, 9, 9, 10);
            } else {
                freya_a64_alu_reg(&gen, FREYA_A64_SDIV, 11, 9, 10);
                freya_a64_msub(&gen, 9, 11, 10, 9);
                freya_a64_patch_here(&gen, done_pos);
            }
            push_reg(&gen, 9);
            break;
        }
        case FREYA_OPCODE_NEG_INT: {
            size_t ok;
            pop_reg(&gen, 9);
            freya_a64_mov_imm64(&gen, 11, (uint64_t)INT64_MIN);
            freya_a64_cmp_reg(&gen, 9, 11);
            ok = freya_a64_b_cond(&gen, FREYA_A64_NE);
            emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW, offset);
            freya_a64_patch_here(&gen, ok);
            freya_a64_alu_reg(&gen, FREYA_A64_SUB, 9, 31, 9);
            push_reg(&gen, 9);
            break;
        }
        case FREYA_OPCODE_BIT_AND_INT:
        case FREYA_OPCODE_BIT_OR_INT:
        case FREYA_OPCODE_BIT_XOR_INT:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_alu_reg(&gen,
                              opcode == FREYA_OPCODE_BIT_AND_INT
                                  ? FREYA_A64_AND
                                  : opcode == FREYA_OPCODE_BIT_OR_INT
                                        ? FREYA_A64_ORR
                                        : FREYA_A64_EOR,
                              9, 9, 10);
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_SHL_INT:
        case FREYA_OPCODE_SHR_INT:
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_cmp_imm(&gen, 10, 64);
            emit_cond_error(&gen, FREYA_A64_HS, FREYA_JIT_ERROR_SHIFT,
                            offset);
            freya_a64_alu_reg(&gen,
                              opcode == FREYA_OPCODE_SHL_INT
                                  ? FREYA_A64_LSLV
                                  : FREYA_A64_ASRV,
                              9, 9, 10);
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_BIT_NOT_INT:
            pop_reg(&gen, 9);
            freya_a64_alu_reg(&gen, FREYA_A64_ORN, 9, 31, 9);
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_NEG_FLOAT:
            pop_reg(&gen, 9);
            freya_a64_mov_imm64(&gen, 10,
                                UINT64_C(0x8000000000000000));
            freya_a64_alu_reg(&gen, FREYA_A64_EOR, 9, 9, 10);
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_NOT:
            pop_reg(&gen, 9);
            freya_a64_cmp_imm(&gen, 9, 0);
            freya_a64_cset(&gen, 9, FREYA_A64_EQ);
            push_reg(&gen, 9);
            break;
        case FREYA_OPCODE_EQ_INT:
        case FREYA_OPCODE_NE_INT:
        case FREYA_OPCODE_LT_INT:
        case FREYA_OPCODE_LE_INT:
        case FREYA_OPCODE_GT_INT:
        case FREYA_OPCODE_GE_INT:
        case FREYA_OPCODE_EQ_BOOL:
        case FREYA_OPCODE_NE_BOOL: {
            int cond = FREYA_A64_EQ;
            pop_reg(&gen, 10);
            pop_reg(&gen, 9);
            freya_a64_cmp_reg(&gen, 9, 10);
            switch (opcode) {
            case FREYA_OPCODE_EQ_INT:
            case FREYA_OPCODE_EQ_BOOL: cond = FREYA_A64_EQ; break;
            case FREYA_OPCODE_NE_INT:
            case FREYA_OPCODE_NE_BOOL: cond = FREYA_A64_NE; break;
            case FREYA_OPCODE_LT_INT: cond = FREYA_A64_LT; break;
            case FREYA_OPCODE_LE_INT: cond = FREYA_A64_LE; break;
            case FREYA_OPCODE_GT_INT: cond = FREYA_A64_GT; break;
            default: cond = FREYA_A64_GE; break;
            }
            freya_a64_cset(&gen, 9, cond);
            push_reg(&gen, 9);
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
            switch (opcode) {
            case FREYA_OPCODE_EQ_FLOAT: cond = FREYA_A64_EQ; break;
            case FREYA_OPCODE_NE_FLOAT: cond = FREYA_A64_NE; break;
            case FREYA_OPCODE_LT_FLOAT: cond = FREYA_A64_LO; break;
            case FREYA_OPCODE_LE_FLOAT: cond = FREYA_A64_LS; break;
            case FREYA_OPCODE_GT_FLOAT: cond = FREYA_A64_GT; break;
            default: cond = FREYA_A64_GE; break;
            }
            freya_a64_cset(&gen, 9, cond);
            push_reg(&gen, 9);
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
            freya_a64_mov_imm32(&gen, 4, (uint32_t)offset);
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
        freya_a64_ldp(&gen, 29, 30, SP, 0);
        freya_a64_ldp(&gen, 19, 20, SP, 16);
        freya_a64_ldp(&gen, 21, 22, SP, 32);
        freya_a64_ldp(&gen, 23, 24, SP, 48);
        freya_a64_add_imm(&gen, SP, SP, frame_bytes, 9);
        freya_a64_ret(&gen);
        freya_jit_codegen_patch(&gen, epilogue);
    }
    code = freya_jit_code_from_buffer(&gen.code, FREYA_JIT_SCALAR,
                                      max_stack);
    freya_jit_codegen_free(&gen);
    free(slot_reg);
    return code;
}

#endif
