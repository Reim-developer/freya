#include "freya/jit.h"

#include <stdlib.h>
#include <string.h>

#include "jit/emit_state.h"
#include "jit/emit.h"
#include "jit/internal.h"
#include "machine/machine.h"


/* Baseline scalar template emission for x86-64 (the ARM64 scalar
   emitter is scalar_arm64.c). The operand stack lives in native
   frame slots addressed by r12; rbx holds the JIT context. Every
   bytecode instruction maps to a fixed native sequence, so the
   emitter stays small and auditable. The three hottest locals
 * live in r13/r14/r15 for the whole frame. Locals and stack slots are
   8-byte scalar bit patterns (integer, double bits, boolean).
 *
 * Calling conventions: System V (Linux, macOS) passes the context
   in rdi and the argument array in rsi; Windows x64 passes them
   in rcx and rdx, helper calls use rcx/rdx/r8/r9 plus a stack
   slot for the fifth argument, and the frame reserves the 32-byte
   shadow space below the operand slots. The prologue keeps rsp
   16-byte aligned at every helper call on both conventions, and
   only callee-saved registers (rbx, r12, rbp) are held across
   calls, which both conventions preserve. */

int64_t freya_jit_value_bits(FreyaValue value) {
    int64_t bits = 0;
    switch (value.kind) {
    case FREYA_TYPE_INTEGER:
        return value.integer_value;
    case FREYA_TYPE_FLOAT:
        memcpy(&bits, &value.float_value, sizeof bits);
        return bits;
    case FREYA_TYPE_BOOLEAN:
        return value.boolean_value ? 1 : 0;
    default:
        return 0;
    }
}

FreyaValue freya_jit_bits_value(FreyaTypeKind kind, int64_t bits) {
    double number;
    switch (kind) {
    case FREYA_TYPE_INTEGER:
        return freya_value_integer(bits);
    case FREYA_TYPE_FLOAT:
        memcpy(&number, &bits, sizeof number);
        return freya_value_float(number);
    case FREYA_TYPE_BOOLEAN:
        return freya_value_boolean(bits != 0);
    default:
        return freya_value_void();
    }
}

#if FREYA_JIT_X86_64

static void push_rax(FreyaJitEmit *gen) {
    FREYA_JIT_EMIT(gen, 0x49, 0x89, 0x04, 0x24);       /* mov [r12], rax */
    FREYA_JIT_EMIT(gen, 0x49, 0x83, 0xc4, 0x08);       /* add r12, 8 */
}

static void pop_rax(FreyaJitEmit *gen) {
    FREYA_JIT_EMIT(gen, 0x49, 0x83, 0xec, 0x08);       /* sub r12, 8 */
    FREYA_JIT_EMIT(gen, 0x49, 0x8b, 0x04, 0x24);       /* mov rax, [r12] */
}

static void pop_rcx(FreyaJitEmit *gen) {
    FREYA_JIT_EMIT(gen, 0x49, 0x83, 0xec, 0x08);       /* sub r12, 8 */
    FREYA_JIT_EMIT(gen, 0x49, 0x8b, 0x0c, 0x24);       /* mov rcx, [r12] */
}

static int32_t local_disp(size_t slot) {
    return -(int32_t)(48 + slot * 8);
}

static void emit_error_stub(FreyaJitEmit *gen, FreyaJitError error,
                            size_t bc_offset) {
    uint32_t error_function;
    uint32_t error_offset;
    freya_jit_error_site(gen, bc_offset, &error_function,
                         &error_offset);
    FREYA_JIT_EMIT(gen, 0xc7, 0x43, 0x0c);             /* mov [rbx+12], func */
    freya_emit_u32(&gen->code, error_function);
    FREYA_JIT_EMIT(gen, 0xc7, 0x43, 0x10);             /* mov [rbx+16], offset */
    freya_emit_u32(&gen->code, error_offset);
    FREYA_JIT_EMIT(gen, 0xc7, 0x43, 0x08);             /* mov [rbx+8], code */
    freya_emit_u32(&gen->code, (uint32_t)error);
    FREYA_JIT_EMIT(gen, 0x31, 0xc0);                   /* xor eax, eax */
    FREYA_JIT_EMIT(gen, 0xe9);                         /* jmp epilogue */
    freya_jit_emit_jump_to(gen, SIZE_MAX);
}

/* Conditional jump (0f cc) to an error stub placed after a jump
   over it. */
static void emit_cond_error(FreyaJitEmit *gen, uint8_t cc,
                            FreyaJitError error, size_t bc_offset) {
    size_t cond_pos;
    size_t over_pos;
    FREYA_JIT_EMIT(gen, 0x0f, cc);
    cond_pos = gen->code.count;
    freya_emit_u32(&gen->code, 0);
    FREYA_JIT_EMIT(gen, 0xe9);
    over_pos = gen->code.count;
    freya_emit_u32(&gen->code, 0);
    freya_emit_patch_rel32(&gen->code, cond_pos, gen->code.count);
    emit_error_stub(gen, error, bc_offset);
    freya_emit_patch_rel32(&gen->code, over_pos, gen->code.count);
}

/* Hot locals live in r13/r14/r15 for the whole frame (see
   freya_jit_hot_locals); all three are callee-saved on System V
   and Windows alike. */
static void emit_mov_rax_hot(FreyaJitEmit *gen, int reg) {
    static const uint8_t modrm[3] = {0xe8, 0xf0, 0xf8};
    FREYA_JIT_EMIT(gen, 0x4c, 0x89, modrm[reg]); /* mov rax, r13+r */
}
static void emit_mov_hot_rax(FreyaJitEmit *gen, int reg) {
    static const uint8_t modrm[3] = {0xc5, 0xc6, 0xc7};
    FREYA_JIT_EMIT(gen, 0x49, 0x89, modrm[reg]); /* mov r13+r, rax */
}
static void emit_inc_hot(FreyaJitEmit *gen, int reg) {
    static const uint8_t modrm[3] = {0xc5, 0xc6, 0xc7};
    FREYA_JIT_EMIT(gen, 0x49, 0xff, modrm[reg]); /* inc r13+r */
}
static void emit_xor_hot(FreyaJitEmit *gen, int reg) {
    static const uint8_t modrm[3] = {0xed, 0xf6, 0xff};
    FREYA_JIT_EMIT(gen, 0x45, 0x31, modrm[reg]); /* xor r13d+r, r13d+r */
}

/* First two scalar-entry arguments: context and the argument
   array at the operand top. */
static void emit_scalar_call_args(FreyaJitEmit *gen, uint16_t argc) {
#if FREYA_JIT_WINDOWS
    if (argc == 0) {
        FREYA_JIT_EMIT(gen, 0x4c, 0x89, 0xe2); /* mov rdx, r12 */
    } else {
        FREYA_JIT_EMIT(gen, 0x49, 0x8d, 0x94, 0x24); /* lea rdx, [r12-n] */
        freya_emit_u32(&gen->code, (uint32_t)(-(int32_t)(argc * 8)));
    }
    FREYA_JIT_EMIT(gen, 0x48, 0x89, 0xd9);     /* mov rcx, rbx */
#else
    if (argc == 0) {
        FREYA_JIT_EMIT(gen, 0x4c, 0x89, 0xe6); /* mov rsi, r12 */
    } else {
        FREYA_JIT_EMIT(gen, 0x49, 0x8d, 0xb4, 0x24); /* lea rsi, [r12-n] */
        freya_emit_u32(&gen->code, (uint32_t)(-(int32_t)(argc * 8)));
    }
    FREYA_JIT_EMIT(gen, 0x48, 0x89, 0xdf);     /* mov rdi, rbx */
#endif
}


/* Peephole fusions. Each consumes following instructions only
   when none of them is a jump target, so the operand stack seen
   at every jump target is exactly the unfused one. Diagnostics
   keep the offset of the fused operation instruction. */
static void consume_next(FreyaJitEmit *gen, const FreyaChunk *chunk,
                         size_t *ip) {
    gen->native_offsets[*ip] = (int64_t)gen->code.count;
    *ip += freya_bytecode_instruction_length(chunk, *ip);
}

static int next_is(const FreyaChunk *chunk, size_t ip,
                   const uint8_t *is_target, FreyaOpcode opcode) {
    return ip < chunk->count && !is_target[ip] &&
           (FreyaOpcode)chunk->code[ip] == opcode;
}

/* The result is in rax: store it directly when a STORE_LOCAL or
   RETURN follows, instead of pushing and popping it. */
static void emit_result(FreyaJitEmit *gen, const FreyaChunk *chunk,
                        size_t *ip, const uint8_t *is_target,
                        const int16_t *slot_reg) {
    if (next_is(chunk, *ip, is_target, FREYA_OPCODE_STORE_LOCAL)) {
        uint16_t slot = freya_jit_read_u16(chunk, *ip + 1);
        consume_next(gen, chunk, ip);
        if (slot_reg[slot] >= 0) {
            emit_mov_hot_rax(gen, slot_reg[slot]);
        } else {
            FREYA_JIT_EMIT(gen, 0x48, 0x89, 0x85); /* mov [rbp-disp], rax */
            freya_emit_u32(&gen->code, (uint32_t)local_disp(slot));
        }
    } else if (next_is(chunk, *ip, is_target, FREYA_OPCODE_RETURN)) {
        consume_next(gen, chunk, ip);
        FREYA_JIT_EMIT(gen, 0xe9);                 /* jmp epilogue */
        freya_jit_emit_jump_to(gen, SIZE_MAX);
    } else {
        push_rax(gen);
    }
}

/* CONST k; binary-op with k in int32 range: operate on the stack
   top in place with an immediate. Also fuses a following
   JUMP_IF_FALSE after a comparison. Returns 1 when fused. */
static int try_const_fusion(FreyaJitEmit *gen,
                            const FreyaChunk *chunk, size_t *ip,
                            const uint8_t *is_target,
                            const int16_t *slot_reg, FreyaValue constant) {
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
        pop_rax(gen);
        FREYA_JIT_EMIT(gen, 0x48, 0x3d);           /* cmp rax, imm32 */
        freya_emit_u32(&gen->code, (uint32_t)bits);
        if (next_is(chunk, *ip, is_target,
                    FREYA_OPCODE_JUMP_IF_FALSE)) {
            int64_t target = (int64_t)*ip + 5 +
                             freya_jit_read_i32(chunk, *ip + 1);
            consume_next(gen, chunk, ip);
            FREYA_JIT_EMIT(gen, 0x0f,
                           freya_jit_x86_compare_inverse_jcc(opcode));
            freya_jit_emit_jump_to(gen, (size_t)target);
        } else {
            FREYA_JIT_EMIT(gen, 0x0f, freya_jit_x86_compare_setcc(opcode), 0xc0);
            FREYA_JIT_EMIT(gen, 0x0f, 0xb6, 0xc0); /* movzx eax, al */
            emit_result(gen, chunk, ip, is_target, slot_reg);
        }
        return 1;
    }
    if (constant.kind != FREYA_TYPE_INTEGER) {
        return 0;
    }
    switch (opcode) {
    case FREYA_OPCODE_ADD_INTEGER:
    case FREYA_OPCODE_SUB_INTEGER:
    case FREYA_OPCODE_MUL_INTEGER:
    case FREYA_OPCODE_BIT_AND_INTEGER:
    case FREYA_OPCODE_BIT_OR_INTEGER:
    case FREYA_OPCODE_BIT_XOR_INTEGER:
        consume_next(gen, chunk, ip);
        pop_rax(gen);
        if (opcode == FREYA_OPCODE_ADD_INTEGER) {
            FREYA_JIT_EMIT(gen, 0x48, 0x05);       /* add rax, imm32 */
        } else if (opcode == FREYA_OPCODE_SUB_INTEGER) {
            FREYA_JIT_EMIT(gen, 0x48, 0x2d);       /* sub rax, imm32 */
        } else if (opcode == FREYA_OPCODE_MUL_INTEGER) {
            FREYA_JIT_EMIT(gen, 0x48, 0x69, 0xc0); /* imul rax, rax, imm32 */
        } else if (opcode == FREYA_OPCODE_BIT_AND_INTEGER) {
            FREYA_JIT_EMIT(gen, 0x48, 0x25);       /* and rax, imm32 */
        } else if (opcode == FREYA_OPCODE_BIT_OR_INTEGER) {
            FREYA_JIT_EMIT(gen, 0x48, 0x0d);       /* or rax, imm32 */
        } else {
            FREYA_JIT_EMIT(gen, 0x48, 0x35);       /* xor rax, imm32 */
        }
        freya_emit_u32(&gen->code, (uint32_t)bits);
        if (opcode == FREYA_OPCODE_ADD_INTEGER ||
            opcode == FREYA_OPCODE_SUB_INTEGER ||
            opcode == FREYA_OPCODE_MUL_INTEGER) {
            emit_cond_error(gen, 0x80, FREYA_JIT_ERROR_OVERFLOW,
                            op_offset);
        }
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    case FREYA_OPCODE_DIV_INTEGER:
    case FREYA_OPCODE_MOD_INTEGER:
        if (bits == 0 || bits == -1) {
            return 0; /* keep the checked generic sequence */
        }
        consume_next(gen, chunk, ip);
        pop_rax(gen);
        FREYA_JIT_EMIT(gen, 0x48, 0xc7, 0xc1);     /* mov rcx, imm32 */
        freya_emit_u32(&gen->code, (uint32_t)bits);
        FREYA_JIT_EMIT(gen, 0x48, 0x99);           /* cqo */
        FREYA_JIT_EMIT(gen, 0x48, 0xf7, 0xf9);     /* idiv rcx */
        if (opcode == FREYA_OPCODE_MOD_INTEGER) {
            FREYA_JIT_EMIT(gen, 0x48, 0x89, 0xd0); /* mov rax, rdx */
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
        pop_rax(gen);
        FREYA_JIT_EMIT(gen, 0x48, 0xc1,
                       opcode == FREYA_OPCODE_SHL_INTEGER ? 0xe0 : 0xf8,
                       (uint8_t)bits);             /* shl/sar rax, imm8 */
        emit_result(gen, chunk, ip, is_target, slot_reg);
        return 1;
    default:
        return 0;
    }
}

/* LOAD_LOCAL x; CONST k; ADD/SUB/MUL; STORE_LOCAL x with x in a
   hot register: update the register in place. */
static int try_hot_update(FreyaJitEmit *gen,
                          const FreyaChunk *chunk, size_t *ip,
                          const uint8_t *is_target,
                          const int16_t *slot_reg, uint16_t slot) {
    size_t const_offset = *ip;
    size_t op_offset;
    FreyaValue constant;
    int64_t bits;
    FreyaOpcode opcode;
    int reg = slot_reg[slot];
    static const uint8_t add_modrm[3] = {0xc5, 0xc6, 0xc7};
    static const uint8_t sub_modrm[3] = {0xed, 0xee, 0xef};
    static const uint8_t mul_modrm[3] = {0xed, 0xf6, 0xff};
    if (reg < 0 || !next_is(chunk, *ip, is_target,
                            FREYA_OPCODE_CONST)) {
        return 0;
    }
    constant = chunk->constants[freya_jit_read_u16(chunk, *ip + 1)];
    bits = freya_jit_value_bits(constant);
    if (constant.kind != FREYA_TYPE_INTEGER || bits < INT32_MIN ||
        bits > INT32_MAX) {
        return 0;
    }
    op_offset = const_offset + 3;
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
    consume_next(gen, chunk, ip);                  /* CONST */
    consume_next(gen, chunk, ip);                  /* operation */
    consume_next(gen, chunk, ip);                  /* STORE_LOCAL */
    if (opcode == FREYA_OPCODE_MUL_INTEGER) {
        FREYA_JIT_EMIT(gen, 0x4d, 0x69, mul_modrm[reg]);
    } else {
        FREYA_JIT_EMIT(gen, 0x49, 0x81,
                       opcode == FREYA_OPCODE_ADD_INTEGER
                           ? add_modrm[reg]
                           : sub_modrm[reg]);
    }
    freya_emit_u32(&gen->code, (uint32_t)bits);
    emit_cond_error(gen, 0x80, FREYA_JIT_ERROR_OVERFLOW, op_offset);
    return 1;
}

/* Emits the OSR entry block after the ordinary prologue's local
   initialization. Entry here means the context osr_offset
   selector is nonzero: it holds the loop head plus one, and the
   argument array (rsi, or rdx on Windows) holds every local slot
   followed by the operand-stack slots at the loop head. The
   selector is cleared before anything can call out, restoring
   the invariant that it is 0 outside a prologue. Each loop head
   gets a dispatch comparison and a stub that copies the operand
   slots at that head's proven depth and jumps to the head; the
   operand top r12 starts at the operand base, exactly where the
   ordinary prologue leaves it. A selector matching no head
   cannot occur (the VM only passes heads of this chunk); it
   falls through to offset 0 rather than faulting. */
static int emit_osr_entry(FreyaJitEmit *gen,
                           const FreyaCompiledFunction *function,
                           const FreyaChunk *chunk,
                           const int16_t *slot_reg,
                           const int32_t *depths, size_t max_stack) {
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
    FREYA_JIT_EMIT(gen, 0x4c, 0x8b, 0x53, 0x30); /* mov r10, [rbx+48] */
    FREYA_JIT_EMIT(gen, 0x48, 0xc7, 0x43, 0x30); /* mov [rbx+48], 0 */
    freya_emit_u32(&gen->code, 0);
    for (i = 0; i < function->max_locals; i++) {
#if FREYA_JIT_WINDOWS
        FREYA_JIT_EMIT(gen, 0x48, 0x8b, 0x82); /* mov rax, [rdx+i*8] */
#else
        FREYA_JIT_EMIT(gen, 0x48, 0x8b, 0x86); /* mov rax, [rsi+i*8] */
#endif
        freya_emit_u32(&gen->code, (uint32_t)(i * 8));
        if (slot_reg[i] >= 0) {
            emit_mov_hot_rax(gen, slot_reg[i]);
        } else {
            FREYA_JIT_EMIT(gen, 0x48, 0x89, 0x85);
            freya_emit_u32(&gen->code, (uint32_t)local_disp(i));
        }
    }
    FREYA_JIT_EMIT(gen, 0x4c, 0x8d, 0xa5); /* lea r12, [rbp-disp] */
    freya_emit_u32(&gen->code,
                   (uint32_t)(-(int32_t)(48 +
                       (function->max_locals + max_stack) * 8)));
    head_count = 0;
    for (scan = 0; scan < chunk->count; scan++) {
        if (!is_head[scan]) {
            continue;
        }
        FREYA_JIT_EMIT(gen, 0x49, 0x81, 0xfa); /* cmp r10, head+1 */
        freya_emit_u32(&gen->code, (uint32_t)(scan + 1));
        FREYA_JIT_EMIT(gen, 0x0f, 0x84);       /* je stub */
        stub_patches[head_count++] = gen->code.count;
        freya_emit_u32(&gen->code, 0);
    }
    FREYA_JIT_EMIT(gen, 0xe9); /* jmp offset 0 (unreachable) */
    freya_jit_emit_jump_to(gen, 0);
    head_count = 0;
    for (scan = 0; scan < chunk->count; scan++) {
        long depth;
        long j;
        if (!is_head[scan]) {
            continue;
        }
        freya_emit_patch_rel32(&gen->code,
                               stub_patches[head_count++],
                               gen->code.count);
        depth = depths[scan] < 0 ? 0 : depths[scan];
        for (j = 0; j < depth; j++) {
#if FREYA_JIT_WINDOWS
            FREYA_JIT_EMIT(gen, 0x48, 0x8b, 0x82);
#else
            FREYA_JIT_EMIT(gen, 0x48, 0x8b, 0x86);
#endif
            freya_emit_u32(
                &gen->code,
                (uint32_t)((function->max_locals + (size_t)j) * 8));
            FREYA_JIT_EMIT(gen, 0x49, 0x89, 0x84, 0x24);
            freya_emit_u32(&gen->code, (uint32_t)(j * 8));
        }
        if (depth > 0) {
            FREYA_JIT_EMIT(gen, 0x49, 0x81, 0xc4); /* add r12, depth*8 */
            freya_emit_u32(&gen->code, (uint32_t)(depth * 8));
        }
        FREYA_JIT_EMIT(gen, 0xe9); /* jmp loop head */
        freya_jit_emit_jump_to(gen, scan);
    }
    free(stub_patches);
    free(is_head);
    return 1;
}

/* osr_depths is NULL for ordinary compilation. When non-NULL it
   holds the proven operand depth at every bytecode offset and
   the prologue gains an on-stack replacement entry: the context
   osr_offset selector (loop head plus one) selects a stub that
   loads every local from the argument array, copies the operand
   slots at the loop head's proven depth, and jumps to the loop
   head. Inlining is disabled for OSR code by the caller, because
   the transform remaps locals and offsets and a live VM frame
   must transfer slot for slot. */
static FreyaJitCode *compile_scalar(const FreyaCompiledProgram *program,
                                    size_t function_index,
                                    size_t max_stack,
                                    const FreyaJitInlined *inlined,
                                    const int32_t *osr_depths) {
    const FreyaCompiledFunction *function =
        inlined != NULL ? &inlined->function
                        : &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    FreyaJitEmit gen;
    size_t frame_bytes;
    size_t ip = 0;
    size_t i;
    size_t osr_patch = 0; /* rel32 of the jne osr_entry, if emitted */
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
       chunk being emitted, inlined callees included. A chunk
       whose kinds cannot be proven here (an inlined callee
       printing a value whose kind the caller stack does not
       state) declines; the caller retries without inlining,
       where eligibility already proved every kind. */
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
    frame_bytes = (function->max_locals + max_stack + 2) * 8;
    frame_bytes = (frame_bytes + 15) & ~(size_t)15;
#if FREYA_JIT_WINDOWS
    /* Shadow space and the fifth-argument slot for helper calls,
       below the operand slots. The extra operand-stack height
       keeps a call's argument array, which sits at the operand
       top, from reaching down into that space at shallow depth,
       where the callee may spill its register arguments. */
    frame_bytes += 32 + max_stack * 8;
#endif
    /* Six saved registers below rbp leave rsp at 8 mod 16, so the
       frame size is 8 mod 16 to keep rsp 16-byte aligned at every
       call. */
    frame_bytes = ((frame_bytes + 15) & ~(size_t)15) + 8;
    /* Prologue. */
    FREYA_JIT_EMIT(&gen, 0x55);                        /* push rbp */
    FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xe5);            /* mov rbp, rsp */
    FREYA_JIT_EMIT(&gen, 0x53);                        /* push rbx */
    FREYA_JIT_EMIT(&gen, 0x41, 0x54);                  /* push r12 */
    FREYA_JIT_EMIT(&gen, 0x41, 0x55);                  /* push r13 */
    FREYA_JIT_EMIT(&gen, 0x41, 0x56);                  /* push r14 */
    FREYA_JIT_EMIT(&gen, 0x41, 0x57);                  /* push r15 */
    FREYA_JIT_EMIT(&gen, 0x48, 0x81, 0xec);            /* sub rsp, frame */
    freya_emit_u32(&gen.code, (uint32_t)frame_bytes);
#if FREYA_JIT_WINDOWS
    FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xcb);            /* mov rbx, rcx */
#else
    FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xfb);            /* mov rbx, rdi */
#endif
    if (osr_depths != NULL && chunk->count > 0) {
        /* OSR selector: nonzero enters at a loop head through
           the emit_osr_entry block after the ordinary
           initialization; zero is an ordinary call. */
        FREYA_JIT_EMIT(&gen, 0x48, 0x83, 0x7b, 0x30, 0x00);
        /* cmp qword [rbx+48], 0 */
        FREYA_JIT_EMIT(&gen, 0x0f, 0x85);              /* jne osr_entry */
        osr_patch = gen.code.count;
        freya_emit_u32(&gen.code, 0);
    }
    for (i = 0; i < function->arity; i++) {
#if FREYA_JIT_WINDOWS
        FREYA_JIT_EMIT(&gen, 0x48, 0x8b, 0x82);        /* mov rax, [rdx+i*8] */
#else
        FREYA_JIT_EMIT(&gen, 0x48, 0x8b, 0x86);        /* mov rax, [rsi+i*8] */
#endif
        freya_emit_u32(&gen.code, (uint32_t)(i * 8));
        if (slot_reg[i] >= 0) {
            emit_mov_hot_rax(&gen, slot_reg[i]);
        } else {
            FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0x85);    /* mov [rbp-disp], rax */
            freya_emit_u32(&gen.code, (uint32_t)local_disp(i));
        }
    }
    for (i = function->arity; i < function->max_locals; i++) {
        if (slot_reg[i] >= 0) {
            emit_xor_hot(&gen, slot_reg[i]);
        }
    }
    if (function->max_locals > function->arity) {
        FREYA_JIT_EMIT(&gen, 0x31, 0xc0);              /* xor eax, eax */
        for (i = function->arity; i < function->max_locals; i++) {
            if (slot_reg[i] < 0) {
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0x85);
                freya_emit_u32(&gen.code, (uint32_t)local_disp(i));
            }
        }
    }
    FREYA_JIT_EMIT(&gen, 0x4c, 0x8d, 0xa5);            /* lea r12, [rbp-disp] */
    freya_emit_u32(&gen.code,
                   (uint32_t)(-(int32_t)(48 +
                       (function->max_locals + max_stack) * 8)));
    if (osr_depths != NULL && chunk->count > 0) {
        size_t body_patch;
        FREYA_JIT_EMIT(&gen, 0xe9);                    /* jmp body */
        body_patch = gen.code.count;
        freya_emit_u32(&gen.code, 0);
        freya_emit_patch_rel32(&gen.code, osr_patch, gen.code.count);
        if (!emit_osr_entry(&gen, function, chunk, slot_reg,
                            osr_depths, max_stack)) {
            freya_jit_emit_free(&gen);
            free(builtin_kinds);
            free(slot_reg);
            free(is_target);
            return NULL;
        }
        freya_emit_patch_rel32(&gen.code, body_patch, gen.code.count);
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
            freya_jit_emit_mov_rax_imm64(&gen,
                               (uint64_t)freya_jit_value_bits(constant));
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_FALSE:
            FREYA_JIT_EMIT(&gen, 0x31, 0xc0);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_TRUE:
            FREYA_JIT_EMIT(&gen, 0xb8, 0x01, 0x00, 0x00, 0x00);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (try_hot_update(&gen, chunk, &ip, is_target,
                               slot_reg, slot)) {
                break;
            }
            if (slot_reg[slot] >= 0) {
                emit_mov_rax_hot(&gen, slot_reg[slot]);
            } else {
                FREYA_JIT_EMIT(&gen, 0x48, 0x8b, 0x85);
                freya_emit_u32(&gen.code,
                               (uint32_t)local_disp(slot));
            }
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            pop_rax(&gen);
            if (slot_reg[slot] >= 0) {
                emit_mov_hot_rax(&gen, slot_reg[slot]);
            } else {
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0x85);
                freya_emit_u32(&gen.code,
                               (uint32_t)local_disp(slot));
            }
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL:
            break; /* scalar locals own nothing */
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
            if (slot_reg[slot] >= 0) {
                emit_inc_hot(&gen, slot_reg[slot]);
            } else {
                FREYA_JIT_EMIT(&gen, 0x48, 0xff, 0x85); /* inc qword [rbp-disp] */
                freya_emit_u32(&gen.code,
                               (uint32_t)local_disp(slot));
            }
            break;
        }
        case FREYA_OPCODE_POP:
            FREYA_JIT_EMIT(&gen, 0x49, 0x83, 0xec, 0x08);
            break;
        case FREYA_OPCODE_DUP:
            FREYA_JIT_EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xf8); /* mov rax,[r12-8] */
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_MUL_INTEGER:
            pop_rcx(&gen);
            pop_rax(&gen);
            if (opcode == FREYA_OPCODE_ADD_INTEGER) {
                FREYA_JIT_EMIT(&gen, 0x48, 0x01, 0xc8);
            } else if (opcode == FREYA_OPCODE_SUB_INTEGER) {
                FREYA_JIT_EMIT(&gen, 0x48, 0x29, 0xc8);
            } else {
                FREYA_JIT_EMIT(&gen, 0x48, 0x0f, 0xaf, 0xc1);
            }
            emit_cond_error(&gen, 0x80, FREYA_JIT_ERROR_OVERFLOW, offset);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
            pop_rcx(&gen);
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc9); /* movq xmm1, rcx */
            FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0); /* movq xmm0, rax */
            if (opcode == FREYA_OPCODE_DIV_FLOAT) {
                size_t jp_pos;
                FREYA_JIT_EMIT(&gen, 0x0f, 0x57, 0xd2);         /* xorps xmm2, xmm2 */
                FREYA_JIT_EMIT(&gen, 0x66, 0x0f, 0x2e, 0xca);   /* ucomisd xmm1, xmm2 */
                FREYA_JIT_EMIT(&gen, 0x0f, 0x8a);               /* jp ok (NaN) */
                jp_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                emit_cond_error(&gen, 0x84,
                                FREYA_JIT_ERROR_DIVISION_BY_ZERO, offset);
                freya_emit_patch_rel32(&gen.code, jp_pos, gen.code.count);
            }
            if (opcode == FREYA_OPCODE_ADD_FLOAT) {
                FREYA_JIT_EMIT(&gen, 0xf2, 0x0f, 0x58, 0xc1);
            } else if (opcode == FREYA_OPCODE_SUB_FLOAT) {
                FREYA_JIT_EMIT(&gen, 0xf2, 0x0f, 0x5c, 0xc1);
            } else if (opcode == FREYA_OPCODE_MUL_FLOAT) {
                FREYA_JIT_EMIT(&gen, 0xf2, 0x0f, 0x59, 0xc1);
            } else {
                FREYA_JIT_EMIT(&gen, 0xf2, 0x0f, 0x5e, 0xc1);
            }
            FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x7e, 0xc0); /* movq rax, xmm0 */
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_MOD_INTEGER: {
            size_t jne1, jne2, done_pos = 0;
            pop_rcx(&gen);
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x48, 0x85, 0xc9);     /* test rcx, rcx */
            emit_cond_error(&gen, 0x84,
                            opcode == FREYA_OPCODE_DIV_INTEGER
                                ? FREYA_JIT_ERROR_DIVISION_BY_ZERO
                                : FREYA_JIT_ERROR_MODULO_BY_ZERO,
                            offset);
            FREYA_JIT_EMIT(&gen, 0x48, 0xba);           /* mov rdx, INT64_MIN */
            freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
            FREYA_JIT_EMIT(&gen, 0x48, 0x39, 0xd0);     /* cmp rax, rdx */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x85);           /* jne ok */
            jne1 = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            FREYA_JIT_EMIT(&gen, 0x48, 0x83, 0xf9, 0xff); /* cmp rcx, -1 */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x85);           /* jne ok */
            jne2 = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            if (opcode == FREYA_OPCODE_DIV_INTEGER) {
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW, offset);
            } else {
                FREYA_JIT_EMIT(&gen, 0x31, 0xc0);       /* xor eax, eax */
                FREYA_JIT_EMIT(&gen, 0xe9);             /* jmp done */
                done_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
            }
            freya_emit_patch_rel32(&gen.code, jne1, gen.code.count);
            freya_emit_patch_rel32(&gen.code, jne2, gen.code.count);
            FREYA_JIT_EMIT(&gen, 0x48, 0x99);           /* cqo */
            FREYA_JIT_EMIT(&gen, 0x48, 0xf7, 0xf9);     /* idiv rcx */
            if (opcode == FREYA_OPCODE_MOD_INTEGER) {
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xd0); /* mov rax, rdx */
                freya_emit_patch_rel32(&gen.code, done_pos,
                                       gen.code.count);
            }
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_NEG_INTEGER: {
            size_t jne_pos;
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x48, 0xba);
            freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
            FREYA_JIT_EMIT(&gen, 0x48, 0x39, 0xd0);     /* cmp rax, rdx */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x85);
            jne_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW, offset);
            freya_emit_patch_rel32(&gen.code, jne_pos, gen.code.count);
            FREYA_JIT_EMIT(&gen, 0x48, 0xf7, 0xd8);     /* neg rax */
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
            pop_rcx(&gen);
            pop_rax(&gen);
            if (opcode == FREYA_OPCODE_BIT_AND_INTEGER) {
                FREYA_JIT_EMIT(&gen, 0x48, 0x21, 0xc8); /* and rax, rcx */
            } else if (opcode == FREYA_OPCODE_BIT_OR_INTEGER) {
                FREYA_JIT_EMIT(&gen, 0x48, 0x09, 0xc8); /* or rax, rcx */
            } else {
                FREYA_JIT_EMIT(&gen, 0x48, 0x31, 0xc8); /* xor rax, rcx */
            }
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
            pop_rcx(&gen);
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x48, 0x83, 0xf9, 0x40); /* cmp rcx, 64 */
            emit_cond_error(&gen, 0x83, FREYA_JIT_ERROR_SHIFT, offset);
            if (opcode == FREYA_OPCODE_SHL_INTEGER) {
                FREYA_JIT_EMIT(&gen, 0x48, 0xd3, 0xe0); /* shl rax, cl */
            } else {
                FREYA_JIT_EMIT(&gen, 0x48, 0xd3, 0xf8); /* sar rax, cl */
            }
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_BIT_NOT_INTEGER:
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x48, 0xf7, 0xd0); /* not rax */
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_NEG_FLOAT:
            pop_rax(&gen);
            freya_jit_emit_mov_rcx_imm64(&gen, UINT64_C(0x8000000000000000));
            FREYA_JIT_EMIT(&gen, 0x48, 0x31, 0xc8);     /* xor rax, rcx */
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        case FREYA_OPCODE_NOT:
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x48, 0x85, 0xc0);     /* test rax, rax */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x94, 0xc0);     /* sete al */
            FREYA_JIT_EMIT(&gen, 0x0f, 0xb6, 0xc0);     /* movzx eax, al */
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
            pop_rcx(&gen);
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x48, 0x39, 0xc8);     /* cmp rax, rcx */
            if (next_is(chunk, ip, is_target,
                        FREYA_OPCODE_JUMP_IF_FALSE)) {
                int64_t target = (int64_t)ip + 5 +
                                 freya_jit_read_i32(chunk, ip + 1);
                consume_next(&gen, chunk, &ip);
                FREYA_JIT_EMIT(&gen, 0x0f,
                               freya_jit_x86_compare_inverse_jcc(opcode));
                freya_jit_emit_jump_to(&gen, (size_t)target);
                break;
            }
            FREYA_JIT_EMIT(&gen, 0x0f, freya_jit_x86_compare_setcc(opcode), 0xc0);
            FREYA_JIT_EMIT(&gen, 0x0f, 0xb6, 0xc0);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT: {
            uint8_t cc = 0x94;
            pop_rcx(&gen);
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc9);
            FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0);
            FREYA_JIT_EMIT(&gen, 0x66, 0x0f, 0x2e, 0xc1); /* ucomisd xmm0, xmm1 */
            if (next_is(chunk, ip, is_target,
                        FREYA_OPCODE_JUMP_IF_FALSE)) {
                /* Jump when the comparison is false, with NaN
                   (unordered: ZF=PF=CF=1) counting as false for
                   every operator except NE. */
                int64_t target = (int64_t)ip + 5 +
                                 freya_jit_read_i32(chunk, ip + 1);
                consume_next(&gen, chunk, &ip);
                switch (opcode) {
                case FREYA_OPCODE_EQ_FLOAT:
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x8a);   /* jp target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x85);   /* jne target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    break;
                case FREYA_OPCODE_NE_FLOAT: {
                    size_t over_pos;
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x8a);   /* jp over */
                    over_pos = gen.code.count;
                    freya_emit_u32(&gen.code, 0);
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x84);   /* je target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    freya_emit_patch_rel32(&gen.code, over_pos,
                                           gen.code.count);
                    break;
                }
                case FREYA_OPCODE_LT_FLOAT:
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x8a);   /* jp target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x83);   /* jae target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    break;
                case FREYA_OPCODE_LE_FLOAT:
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x8a);   /* jp target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x87);   /* ja target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    break;
                case FREYA_OPCODE_GT_FLOAT:
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x86);   /* jbe target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    break;
                default:                                /* GE */
                    FREYA_JIT_EMIT(&gen, 0x0f, 0x82);   /* jb target */
                    freya_jit_emit_jump_to(&gen, (size_t)target);
                    break;
                }
                break;
            }
            switch (opcode) {
            case FREYA_OPCODE_EQ_FLOAT: cc = 0x94; break;
            case FREYA_OPCODE_NE_FLOAT: cc = 0x95; break;
            case FREYA_OPCODE_LT_FLOAT: cc = 0x92; break;
            case FREYA_OPCODE_LE_FLOAT: cc = 0x96; break;
            case FREYA_OPCODE_GT_FLOAT: cc = 0x97; break;
            default: cc = 0x93; break;
            }
            FREYA_JIT_EMIT(&gen, 0x0f, cc, 0xc0);       /* setcc al */
            if (opcode == FREYA_OPCODE_NE_FLOAT) {
                FREYA_JIT_EMIT(&gen, 0x0f, 0x9a, 0xc1); /* setp cl (NaN) */
                FREYA_JIT_EMIT(&gen, 0x08, 0xc8);       /* or al, cl */
            } else if (opcode != FREYA_OPCODE_GT_FLOAT) {
                FREYA_JIT_EMIT(&gen, 0x0f, 0x9b, 0xc1); /* setnp cl */
                FREYA_JIT_EMIT(&gen, 0x20, 0xc8);       /* and al, cl */
            }
            FREYA_JIT_EMIT(&gen, 0x0f, 0xb6, 0xc0);
            emit_result(&gen, chunk, &ip, is_target, slot_reg);
            break;
        }
        case FREYA_OPCODE_JUMP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            FREYA_JIT_EMIT(&gen, 0xe9);
            freya_jit_emit_jump_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            if (opcode == FREYA_OPCODE_JUMP_IF_FALSE) {
                pop_rax(&gen);
            } else {
                FREYA_JIT_EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xf8);
            }
            FREYA_JIT_EMIT(&gen, 0x48, 0x85, 0xc0);     /* test rax, rax */
            FREYA_JIT_EMIT(&gen, 0x0f,
                 opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP ? 0x85 : 0x84);
            freya_jit_emit_jump_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_CALL: {
            /* Direct call when the callee already compiled to
               scalar native code: check and account the shared
               depth limit here, exactly as the helper does, and
               propagate a recorded error the same way. Uncompiled,
               general-path, and VM callees take the helper, which
               counts the call and compiles hot functions. */
            uint16_t callee = freya_jit_read_u16(chunk, offset + 1);
            uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
            size_t jne_pos;
            size_t helper_pos;
            size_t check_pos;
            size_t skip_pos;
            FREYA_JIT_EMIT(&gen, 0x4c, 0x8b, 0x53, 0x18); /* mov r10, [rbx+24] */
            FREYA_JIT_EMIT(&gen, 0x49, 0x81, 0x3a);       /* cmp qword [r10], 256 */
            freya_emit_u32(&gen.code, 256);
            emit_cond_error(&gen, 0x83,
                            FREYA_JIT_ERROR_RECURSION_LIMIT, offset);
            if (inlined != NULL && inlined->inline_check[offset]) {
                /* Inlined leaf callee: the depth check above is
                   the whole call; the body follows inline. */
                break;
            }
            FREYA_JIT_EMIT(&gen, 0x48, 0x8b, 0x43, 0x20); /* mov rax, [rbx+32] */
            FREYA_JIT_EMIT(&gen, 0x48, 0x8b, 0x80);       /* mov rax, [rax+callee*8] */
            freya_emit_u32(&gen.code, (uint32_t)callee * 8);
            FREYA_JIT_EMIT(&gen, 0x48, 0x85, 0xc0);       /* test rax, rax */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x84);             /* je helper */
            helper_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            FREYA_JIT_EMIT(&gen, 0x49, 0xff, 0x02);       /* inc qword [r10] */
            FREYA_JIT_EMIT(&gen, 0x4c, 0x8b, 0x5b, 0x28); /* mov r11, [rbx+40] */
            FREYA_JIT_EMIT(&gen, 0x4d, 0x85, 0xdb);       /* test r11, r11 */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x84);             /* je skip */
            skip_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            FREYA_JIT_EMIT(&gen, 0x49, 0xff, 0x03);       /* inc qword [r11] */
            freya_emit_patch_rel32(&gen.code, skip_pos, gen.code.count);
            emit_scalar_call_args(&gen, argc);
            FREYA_JIT_EMIT(&gen, 0xff, 0xd0);             /* call rax */
            FREYA_JIT_EMIT(&gen, 0x4c, 0x8b, 0x53, 0x18); /* mov r10, [rbx+24] */
            FREYA_JIT_EMIT(&gen, 0x49, 0xff, 0x0a);       /* dec qword [r10] */
            FREYA_JIT_EMIT(&gen, 0xe9);                   /* jmp check */
            check_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            freya_emit_patch_rel32(&gen.code, helper_pos, gen.code.count);
            emit_scalar_call_args(&gen, argc);
#if FREYA_JIT_WINDOWS
            FREYA_JIT_EMIT(&gen, 0x41, 0xb8);           /* mov r8d, callee */
            freya_emit_u32(&gen.code, callee);
            FREYA_JIT_EMIT(&gen, 0x41, 0xb9);           /* mov r9d, caller */
            freya_emit_u32(&gen.code, (uint32_t)function_index);
            FREYA_JIT_EMIT(&gen, 0xc7, 0x44, 0x24, 0x20); /* mov [rsp+32], offset */
            freya_emit_u32(&gen.code, gen.error_offset != NULL
                                          ? gen.error_offset[offset]
                                          : (uint32_t)offset);
#else
            FREYA_JIT_EMIT(&gen, 0xba);                 /* mov edx, callee */
            freya_emit_u32(&gen.code, callee);
            FREYA_JIT_EMIT(&gen, 0xb9);                 /* mov ecx, caller */
            freya_emit_u32(&gen.code, (uint32_t)function_index);
            FREYA_JIT_EMIT(&gen, 0x41, 0xb8);           /* mov r8d, offset */
            freya_emit_u32(&gen.code, gen.error_offset != NULL
                                          ? gen.error_offset[offset]
                                          : (uint32_t)offset);
#endif
            freya_jit_emit_mov_rax_imm64(
                &gen, (uint64_t)(uintptr_t)&freya_jit_call_helper);
            FREYA_JIT_EMIT(&gen, 0xff, 0xd0);           /* call rax */
            freya_emit_patch_rel32(&gen.code, check_pos, gen.code.count);
            FREYA_JIT_EMIT(&gen, 0x83, 0x7b, 0x08, 0x00); /* cmp [rbx+8], 0 */
            FREYA_JIT_EMIT(&gen, 0x0f, 0x85);           /* jne propagate */
            jne_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            if (argc > 0) {
                FREYA_JIT_EMIT(&gen, 0x49, 0x81, 0xec); /* sub r12, argc*8 */
                freya_emit_u32(&gen.code, (uint32_t)(argc * 8));
            }
            push_rax(&gen);
            {
                size_t over_pos;
                FREYA_JIT_EMIT(&gen, 0xe9);
                over_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                freya_emit_patch_rel32(&gen.code, jne_pos,
                                       gen.code.count);
                FREYA_JIT_EMIT(&gen, 0x31, 0xc0);       /* xor eax, eax */
                FREYA_JIT_EMIT(&gen, 0xe9);
                freya_jit_emit_jump_to(&gen, SIZE_MAX);
                freya_emit_patch_rel32(&gen.code, over_pos,
                                       gen.code.count);
            }
            break;
        }
        case FREYA_OPCODE_CALL_BUILTIN: {
            /* The scalar builtins eligibility admits, with the
               operand kind inference proved. print calls the VM
               helper, which runs the shared builtin handler on
               the materialized operand, so formatting, flushing,
               and finalizer drains are the VM semantics exactly.
               assert tests the proven boolean bits inline and
               records the assertion error at its own span. The
               rest
               emit inline: abs of INT64_MIN overflows, min and
               max take the second operand unless the first is
               strictly smaller or greater (a NaN on either side
               and equal signed zeros yield the second operand,
               which cmovge/cmovle and minsd/maxsd already
               return), sqrt of a negative float is a runtime
               error while sqrt of NaN is NaN, and floor and
               ceil round toward negative and positive infinity
               with NaN, infinities, and signed zeros preserved,
               as the C library functions in the VM handler do. */
            FreyaBuiltin builtin =
                (FreyaBuiltin)chunk->code[offset + 1];
            if (builtin == FREYA_BUILTIN_PRINT) {
                uint32_t error_function;
                uint32_t error_offset;
                uint32_t packed =
                    (uint32_t)builtin |
                    ((uint32_t)builtin_kinds[offset] << 8);
                size_t jne_pos;
                size_t over_pos;
                freya_jit_error_site(&gen, offset, &error_function,
                                     &error_offset);
                pop_rax(&gen);
#if FREYA_JIT_WINDOWS
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xc2); /* mov rdx, rax */
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xd9); /* mov rcx, rbx */
                FREYA_JIT_EMIT(&gen, 0x41, 0xb8);       /* mov r8d, packed */
                freya_emit_u32(&gen.code, packed);
                FREYA_JIT_EMIT(&gen, 0x41, 0xb9);       /* mov r9d, caller */
                freya_emit_u32(&gen.code, error_function);
                FREYA_JIT_EMIT(&gen, 0xc7, 0x44, 0x24, 0x20);
                freya_emit_u32(&gen.code, error_offset);
#else
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xc6); /* mov rsi, rax */
                FREYA_JIT_EMIT(&gen, 0x48, 0x89, 0xdf); /* mov rdi, rbx */
                FREYA_JIT_EMIT(&gen, 0xba);             /* mov edx, packed */
                freya_emit_u32(&gen.code, packed);
                FREYA_JIT_EMIT(&gen, 0xb9);             /* mov ecx, caller */
                freya_emit_u32(&gen.code, error_function);
                FREYA_JIT_EMIT(&gen, 0x41, 0xb8);       /* mov r8d, offset */
                freya_emit_u32(&gen.code, error_offset);
#endif
                freya_jit_emit_mov_rax_imm64(
                    &gen,
                    (uint64_t)(uintptr_t)
                        &freya_jit_scalar_builtin_helper);
                FREYA_JIT_EMIT(&gen, 0xff, 0xd0);       /* call rax */
                FREYA_JIT_EMIT(&gen, 0x83, 0x7b, 0x08, 0x00);
                FREYA_JIT_EMIT(&gen, 0x0f, 0x85);       /* jne propagate */
                jne_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                FREYA_JIT_EMIT(&gen, 0x31, 0xc0);       /* xor eax, eax */
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
                FREYA_JIT_EMIT(&gen, 0xe9);             /* jmp over */
                over_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                freya_emit_patch_rel32(&gen.code, jne_pos,
                                       gen.code.count);
                FREYA_JIT_EMIT(&gen, 0x31, 0xc0);
                FREYA_JIT_EMIT(&gen, 0xe9);
                freya_jit_emit_jump_to(&gen, SIZE_MAX);
                freya_emit_patch_rel32(&gen.code, over_pos,
                                       gen.code.count);
            } else if (builtin == FREYA_BUILTIN_ASSERT) {
                pop_rax(&gen);
                FREYA_JIT_EMIT(&gen, 0x48, 0x85, 0xc0);
                emit_cond_error(&gen, 0x84,
                                FREYA_JIT_ERROR_ASSERTION, offset);
                FREYA_JIT_EMIT(&gen, 0x31, 0xc0);       /* xor eax, eax */
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_ABS_INTEGER) {
                size_t jne_pos;
                size_t jns_pos;
                pop_rax(&gen);
                FREYA_JIT_EMIT(&gen, 0x48, 0xba);
                freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
                FREYA_JIT_EMIT(&gen, 0x48, 0x39, 0xd0);
                FREYA_JIT_EMIT(&gen, 0x0f, 0x85);       /* jne ok */
                jne_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW,
                                offset);
                freya_emit_patch_rel32(&gen.code, jne_pos,
                                       gen.code.count);
                FREYA_JIT_EMIT(&gen, 0x48, 0x85, 0xc0);
                FREYA_JIT_EMIT(&gen, 0x0f, 0x89);       /* jns done */
                jns_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                FREYA_JIT_EMIT(&gen, 0x48, 0xf7, 0xd8); /* neg rax */
                freya_emit_patch_rel32(&gen.code, jns_pos,
                                       gen.code.count);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_ABS_FLOAT) {
                pop_rax(&gen);
                freya_jit_emit_mov_rcx_imm64(
                    &gen, UINT64_C(0x7fffffffffffffff));
                FREYA_JIT_EMIT(&gen, 0x48, 0x21, 0xc8); /* and rax, rcx */
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_MIN_INTEGER ||
                       builtin == FREYA_BUILTIN_MAX_INTEGER) {
                pop_rcx(&gen);
                pop_rax(&gen);
                FREYA_JIT_EMIT(&gen, 0x48, 0x39, 0xc8); /* cmp rax, rcx */
                /* cmovge or cmovle rax, rcx: select the second
                   operand exactly when the first does not
                   strictly win. */
                FREYA_JIT_EMIT(&gen, 0x48, 0x0f,
                               builtin == FREYA_BUILTIN_MIN_INTEGER
                                   ? 0x4d
                                   : 0x4e,
                               0xc1);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_MIN_FLOAT ||
                       builtin == FREYA_BUILTIN_MAX_FLOAT) {
                pop_rcx(&gen);
                pop_rax(&gen);
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc9);
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0);
                FREYA_JIT_EMIT(&gen, 0xf2, 0x0f,
                               builtin == FREYA_BUILTIN_MIN_FLOAT
                                   ? 0x5d
                                   : 0x5f,
                               0xc1); /* minsd or maxsd xmm0, xmm1 */
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x7e, 0xc0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else if (builtin == FREYA_BUILTIN_SQRT) {
                size_t jp_pos;
                pop_rax(&gen);
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0);
                FREYA_JIT_EMIT(&gen, 0x0f, 0x57, 0xd2);
                FREYA_JIT_EMIT(&gen, 0x66, 0x0f, 0x2e, 0xc2);
                FREYA_JIT_EMIT(&gen, 0x0f, 0x8a);       /* jp ok (NaN) */
                jp_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                emit_cond_error(&gen, 0x82,
                                FREYA_JIT_ERROR_SQRT_NEGATIVE,
                                offset);
                freya_emit_patch_rel32(&gen.code, jp_pos,
                                       gen.code.count);
                FREYA_JIT_EMIT(&gen, 0xf2, 0x0f, 0x51, 0xc0);
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x7e, 0xc0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            } else { /* floor or ceil */
                pop_rax(&gen);
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0);
                FREYA_JIT_EMIT(&gen, 0x66, 0x0f, 0x3a, 0x0b, 0xc0,
                               builtin == FREYA_BUILTIN_FLOOR
                                   ? 0x01
                                   : 0x02); /* roundsd xmm0, xmm0, imm */
                FREYA_JIT_EMIT(&gen, 0x66, 0x48, 0x0f, 0x7e, 0xc0);
                emit_result(&gen, chunk, &ip, is_target, slot_reg);
            }
            break;
        }
        case FREYA_OPCODE_RETURN:
            pop_rax(&gen);
            FREYA_JIT_EMIT(&gen, 0xe9);
            freya_jit_emit_jump_to(&gen, SIZE_MAX);
            break;
        default:
            break; /* eligibility proved this unreachable */
        }
    }
    /* Epilogue. */
    {
        size_t epilogue = gen.code.count;
        FREYA_JIT_EMIT(&gen, 0x48, 0x8d, 0x65, 0xd8);   /* lea rsp, [rbp-40] */
        FREYA_JIT_EMIT(&gen, 0x41, 0x5f);               /* pop r15 */
        FREYA_JIT_EMIT(&gen, 0x41, 0x5e);               /* pop r14 */
        FREYA_JIT_EMIT(&gen, 0x41, 0x5d);               /* pop r13 */
        FREYA_JIT_EMIT(&gen, 0x41, 0x5c);               /* pop r12 */
        FREYA_JIT_EMIT(&gen, 0x5b);                     /* pop rbx */
        FREYA_JIT_EMIT(&gen, 0x5d);                     /* pop rbp */
        FREYA_JIT_EMIT(&gen, 0xc3);                     /* ret */
        freya_jit_emit_patch(&gen, epilogue);
    }
    {
        FreyaJitUnwind unwind = {FREYA_JIT_UNWIND_X64_SCALAR,
                                 frame_bytes, 0};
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

#endif /* FREYA_JIT_X86_64 scalar emitter */

/* Shared compilation. osr selects code the VM may enter at a
   loop head with a live frame: scalar code then skips the
   inlining transform (which remaps locals and offsets) and
   gains the OSR prologue entry; general code inlines under both
   entries, because its resume dispatch maps original loop
   heads to transformed offsets and the transfer zeroes the
   inline locals area below the operand stack. */
static FreyaJitCode *compile_common(
    const FreyaCompiledProgram *program, size_t function_index,
    int osr) {
#if FREYA_JIT_SUPPORTED
    /* The emitters assume the machine description's baseline:
       128-bit SIMD (SSE2 doubles / NEON) and the argument
       registers it names. If the description ever disagrees
       with the compiled target, stay on the VM rather than
       emit code for the wrong machine. */
    const FreyaMachineDesc *machine = freya_machine_desc();
    FreyaJitKind kind = FREYA_JIT_NONE;
    if (machine->simd_width_bits < 128 ||
        machine->arg_register_count == 0) {
        return NULL;
    }
    size_t max_stack = 0;
    size_t chunk_count = program->functions[function_index].chunk.count;
    int32_t *depths =
        (int32_t *)malloc((chunk_count == 0 ? 1 : chunk_count) *
                          sizeof *depths);
    FreyaJitCode *code;
    if (depths == NULL) {
        return NULL;
    }
    if (!freya_jit_analyze(program, function_index, &kind, &max_stack,
                           depths)) {
        free(depths);
        return NULL;
    }
    if (kind == FREYA_JIT_SCALAR) {
        FreyaJitInlined inlined = {0};
        const FreyaJitInlined *inlined_ptr = NULL;
        if (!osr &&
            freya_jit_inline_small_callees(program, function_index,
                                           max_stack, &inlined)) {
            inlined_ptr = &inlined;
        }
#if FREYA_JIT_X86_64
        code = compile_scalar(program, function_index, max_stack,
                              inlined_ptr, osr ? depths : NULL);
        if (code == NULL && inlined_ptr != NULL) {
            /* The transformed chunk could not prove a scalar
               builtin operand kind the separate functions
               proved; compile the caller plain instead of
               losing native code entirely. */
            code = compile_scalar(program, function_index,
                                  max_stack, NULL, NULL);
        }
#else
        code = freya_jit_compile_scalar_arm64(
            program, function_index, max_stack, inlined_ptr,
            osr ? depths : NULL);
        if (code == NULL && inlined_ptr != NULL) {
            code = freya_jit_compile_scalar_arm64(
                program, function_index, max_stack, NULL, NULL);
        }
#endif
        if (code != NULL) {
            code->locals =
                program->functions[function_index].max_locals;
        }
        if (inlined_ptr != NULL) {
            freya_jit_inlined_free(&inlined);
        }
    } else {
        /* General inlining applies to ordinary callers only: a
           generator or async body suspends with its slots in
           the function's own layout, so it never inlines. An
           ordinary caller inlines under both entries; the
           resume dispatch maps original loop heads through the
           entry map, so OSR code needs no separate form. */
        const FreyaCompiledFunction *function =
            &program->functions[function_index];
        FreyaJitInlined inlined = {0};
        const FreyaJitInlined *inlined_ptr = NULL;
        if (!function->is_generator && !function->is_async &&
            freya_jit_inline_general_callees(program, function_index,
                                             max_stack, depths,
                                             &inlined)) {
            inlined_ptr = &inlined;
        }
        code = freya_jit_compile_general(program, function_index,
                                         max_stack, depths,
                                         inlined_ptr);
        if (code != NULL) {
            code->locals = inlined_ptr != NULL
                               ? inlined.function.max_locals
                               : function->max_locals;
        }
        if (inlined_ptr != NULL) {
            freya_jit_inlined_free(&inlined);
        }
    }
    free(depths);
    return code;
#else
    (void)program;
    (void)function_index;
    (void)osr;
    return NULL;
#endif
}

FreyaJitCode *freya_jit_compile(const FreyaCompiledProgram *program,
                                size_t function_index) {
    return compile_common(program, function_index, 0);
}

FreyaJitCode *freya_jit_compile_osr(
    const FreyaCompiledProgram *program, size_t function_index) {
    return compile_common(program, function_index, 1);
}

FreyaJitKind freya_jit_code_kind(const FreyaJitCode *code) {
    return code == NULL ? FREYA_JIT_NONE : code->kind;
}

FreyaJitEntry freya_jit_code_entry(const FreyaJitCode *code) {
    return code == NULL ? NULL : code->entry;
}

FreyaJitGeneralEntry
freya_jit_code_general_entry(const FreyaJitCode *code) {
    return code == NULL ? NULL : code->general_entry;
}

size_t freya_jit_code_max_stack(const FreyaJitCode *code) {
    return code == NULL ? 0 : code->max_stack;
}

size_t freya_jit_code_locals(const FreyaJitCode *code) {
    return code == NULL ? 0 : code->locals;
}

int freya_jit_code_has_unwind(const FreyaJitCode *code) {
    return code != NULL && code->unwind_table != NULL;
}

void freya_jit_code_free(FreyaJitCode *code) {
    if (code == NULL) {
        return;
    }
    freya_jit_code_release_mapping(code);
    free(code);
}

const FreyaJitInterface *freya_jit_interface(void) {
    static const FreyaJitInterface interface = {
        freya_jit_compile,   freya_jit_compile_osr,
        freya_jit_code_kind, freya_jit_code_entry,
        freya_jit_code_general_entry, freya_jit_code_max_stack,
        freya_jit_code_free, freya_jit_value_bits,
        freya_jit_bits_value, freya_jit_code_locals,
    };
    return &interface;
}
