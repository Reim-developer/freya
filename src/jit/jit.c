#include "jit/jit.h"

#include <stdlib.h>
#include <string.h>

#include "jit/emit.h"
#include "jit/internal.h"

#if FREYA_JIT_X86_64
#include <sys/mman.h>
#include <unistd.h>
#endif

/* Baseline template codegen. The operand stack lives in native
   frame slots addressed by r12; rbx holds the JIT context. Every
   bytecode instruction maps to a fixed native sequence, so the
   emitter stays small and auditable. Locals and stack slots are
   8-byte scalar bit patterns (int, double bits, bool). */

struct FreyaJitCode {
    void *base;
    size_t size;
    FreyaJitEntry entry;
};

int64_t freya_jit_value_bits(FreyaValue value) {
    int64_t bits = 0;
    switch (value.kind) {
    case FREYA_TYPE_INT:
        return value.int_value;
    case FREYA_TYPE_FLOAT:
        memcpy(&bits, &value.float_value, sizeof bits);
        return bits;
    case FREYA_TYPE_BOOL:
        return value.bool_value ? 1 : 0;
    default:
        return 0;
    }
}

FreyaValue freya_jit_bits_value(FreyaTypeKind kind, int64_t bits) {
    double number;
    switch (kind) {
    case FREYA_TYPE_INT:
        return freya_value_int(bits);
    case FREYA_TYPE_FLOAT:
        memcpy(&number, &bits, sizeof number);
        return freya_value_float(number);
    case FREYA_TYPE_BOOL:
        return freya_value_bool(bits != 0);
    default:
        return freya_value_void();
    }
}

#if FREYA_JIT_X86_64

typedef struct {
    size_t pos;         /* displacement field position */
    size_t target_bc;   /* bytecode target, or SIZE_MAX: epilogue */
} Patch;

typedef struct {
    FreyaEmitBuffer code;
    Patch *patches;
    size_t patch_count;
    size_t patch_capacity;
    int64_t *native_offsets; /* per bytecode offset */
    size_t function_index;
} Codegen;

static void emit(Codegen *gen, const uint8_t *bytes, size_t count) {
    freya_emit_bytes(&gen->code, bytes, count);
}

#define EMIT(gen, ...)                                                        \
    do {                                                                      \
        const uint8_t bytes_[] = {__VA_ARGS__};                        \
        emit((gen), bytes_, sizeof bytes_);                                   \
    } while (0)

static void add_patch(Codegen *gen, size_t pos, size_t target_bc) {
    if (gen->patch_count == gen->patch_capacity) {
        gen->patch_capacity =
            gen->patch_capacity == 0 ? 32 : gen->patch_capacity * 2;
        gen->patches = (Patch *)realloc(
            gen->patches, gen->patch_capacity * sizeof *gen->patches);
        if (gen->patches == NULL) {
            exit(2);
        }
    }
    gen->patches[gen->patch_count].pos = pos;
    gen->patches[gen->patch_count].target_bc = target_bc;
    gen->patch_count++;
}

/* Emits a rel32 jump to a bytecode target; opcode bytes precede. */
static void emit_jump_to(Codegen *gen, size_t target_bc) {
    add_patch(gen, gen->code.count, target_bc);
    freya_emit_u32(&gen->code, 0);
}

static void push_rax(Codegen *gen) {
    EMIT(gen, 0x49, 0x89, 0x04, 0x24);       /* mov [r12], rax */
    EMIT(gen, 0x49, 0x83, 0xc4, 0x08);       /* add r12, 8 */
}

static void pop_rax(Codegen *gen) {
    EMIT(gen, 0x49, 0x83, 0xec, 0x08);       /* sub r12, 8 */
    EMIT(gen, 0x49, 0x8b, 0x04, 0x24);       /* mov rax, [r12] */
}

static void pop_rcx(Codegen *gen) {
    EMIT(gen, 0x49, 0x83, 0xec, 0x08);       /* sub r12, 8 */
    EMIT(gen, 0x49, 0x8b, 0x0c, 0x24);       /* mov rcx, [r12] */
}

static int32_t local_disp(size_t slot) {
    return -(int32_t)(24 + slot * 8);
}

static void emit_error_stub(Codegen *gen, FreyaJitError error,
                            size_t bc_offset) {
    EMIT(gen, 0xc7, 0x43, 0x0c);             /* mov [rbx+12], func */
    freya_emit_u32(&gen->code, (uint32_t)gen->function_index);
    EMIT(gen, 0xc7, 0x43, 0x10);             /* mov [rbx+16], offset */
    freya_emit_u32(&gen->code, (uint32_t)bc_offset);
    EMIT(gen, 0xc7, 0x43, 0x08);             /* mov [rbx+8], code */
    freya_emit_u32(&gen->code, (uint32_t)error);
    EMIT(gen, 0x31, 0xc0);                   /* xor eax, eax */
    EMIT(gen, 0xe9);                         /* jmp epilogue */
    emit_jump_to(gen, SIZE_MAX);
}

/* Conditional jump (0f cc) to an error stub placed after a jump
   over it. */
static void emit_cond_error(Codegen *gen, uint8_t cc,
                            FreyaJitError error, size_t bc_offset) {
    size_t cond_pos;
    size_t over_pos;
    EMIT(gen, 0x0f, cc);
    cond_pos = gen->code.count;
    freya_emit_u32(&gen->code, 0);
    EMIT(gen, 0xe9);
    over_pos = gen->code.count;
    freya_emit_u32(&gen->code, 0);
    freya_emit_patch_rel32(&gen->code, cond_pos, gen->code.count);
    emit_error_stub(gen, error, bc_offset);
    freya_emit_patch_rel32(&gen->code, over_pos, gen->code.count);
}

static void emit_mov_rax_imm64(Codegen *gen, uint64_t value) {
    EMIT(gen, 0x48, 0xb8);
    freya_emit_u64(&gen->code, value);
}

static void emit_mov_rcx_imm64(Codegen *gen, uint64_t value) {
    EMIT(gen, 0x48, 0xb9);
    freya_emit_u64(&gen->code, value);
}

FreyaJitCode *freya_jit_compile(const FreyaCompiledProgram *program,
                                size_t function_index) {
    const FreyaCompiledFunction *function =
        &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    Codegen gen;
    size_t max_stack = 0;
    size_t frame_bytes;
    size_t ip = 0;
    size_t i;
    FreyaJitCode *code;
    long page_size;
    size_t map_size;
    void *base;
    if (!freya_jit_eligible(program, function_index, &max_stack)) {
        return NULL;
    }
    memset(&gen, 0, sizeof gen);
    freya_emit_init(&gen.code);
    gen.function_index = function_index;
    gen.native_offsets =
        (int64_t *)malloc((chunk->count + 1) * sizeof *gen.native_offsets);
    if (gen.native_offsets == NULL) {
        return NULL;
    }
    for (i = 0; i <= chunk->count; i++) {
        gen.native_offsets[i] = -1;
    }
    frame_bytes = (function->max_locals + max_stack + 2) * 8;
    frame_bytes = (frame_bytes + 15) & ~(size_t)15;
    /* Prologue. */
    EMIT(&gen, 0x55);                        /* push rbp */
    EMIT(&gen, 0x48, 0x89, 0xe5);            /* mov rbp, rsp */
    EMIT(&gen, 0x53);                        /* push rbx */
    EMIT(&gen, 0x41, 0x54);                  /* push r12 */
    EMIT(&gen, 0x48, 0x81, 0xec);            /* sub rsp, frame */
    freya_emit_u32(&gen.code, (uint32_t)frame_bytes);
    EMIT(&gen, 0x48, 0x89, 0xfb);            /* mov rbx, rdi */
    for (i = 0; i < function->arity; i++) {
        EMIT(&gen, 0x48, 0x8b, 0x86);        /* mov rax, [rsi+i*8] */
        freya_emit_u32(&gen.code, (uint32_t)(i * 8));
        EMIT(&gen, 0x48, 0x89, 0x85);        /* mov [rbp-disp], rax */
        freya_emit_u32(&gen.code, (uint32_t)local_disp(i));
    }
    if (function->max_locals > function->arity) {
        EMIT(&gen, 0x31, 0xc0);              /* xor eax, eax */
        for (i = function->arity; i < function->max_locals; i++) {
            EMIT(&gen, 0x48, 0x89, 0x85);
            freya_emit_u32(&gen.code, (uint32_t)local_disp(i));
        }
    }
    EMIT(&gen, 0x4c, 0x8d, 0xa5);            /* lea r12, [rbp-disp] */
    freya_emit_u32(&gen.code,
                   (uint32_t)(-(int32_t)(24 +
                       (function->max_locals + max_stack) * 8)));

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t offset = ip;
        gen.native_offsets[ip] = (int64_t)gen.code.count;
        ip += 1 + (size_t)freya_jit_operand_length(opcode);
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            FreyaValue constant =
                chunk->constants[freya_jit_read_u16(chunk, offset + 1)];
            emit_mov_rax_imm64(&gen,
                               (uint64_t)freya_jit_value_bits(constant));
            push_rax(&gen);
            break;
        }
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_FALSE:
            EMIT(&gen, 0x31, 0xc0);
            push_rax(&gen);
            break;
        case FREYA_OPCODE_TRUE:
            EMIT(&gen, 0xb8, 0x01, 0x00, 0x00, 0x00);
            push_rax(&gen);
            break;
        case FREYA_OPCODE_LOAD_LOCAL:
            EMIT(&gen, 0x48, 0x8b, 0x85);
            freya_emit_u32(&gen.code, (uint32_t)local_disp(
                freya_jit_read_u16(chunk, offset + 1)));
            push_rax(&gen);
            break;
        case FREYA_OPCODE_STORE_LOCAL:
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0x89, 0x85);
            freya_emit_u32(&gen.code, (uint32_t)local_disp(
                freya_jit_read_u16(chunk, offset + 1)));
            break;
        case FREYA_OPCODE_RELEASE_LOCAL:
            break; /* scalar locals own nothing */
        case FREYA_OPCODE_INC_LOCAL:
            EMIT(&gen, 0x48, 0xff, 0x85);    /* inc qword [rbp-disp] */
            freya_emit_u32(&gen.code, (uint32_t)local_disp(
                freya_jit_read_u16(chunk, offset + 1)));
            break;
        case FREYA_OPCODE_POP:
            EMIT(&gen, 0x49, 0x83, 0xec, 0x08);
            break;
        case FREYA_OPCODE_DUP:
            EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xf8); /* mov rax,[r12-8] */
            push_rax(&gen);
            break;
        case FREYA_OPCODE_ADD_INT:
        case FREYA_OPCODE_SUB_INT:
        case FREYA_OPCODE_MUL_INT:
            pop_rcx(&gen);
            pop_rax(&gen);
            if (opcode == FREYA_OPCODE_ADD_INT) {
                EMIT(&gen, 0x48, 0x01, 0xc8);
            } else if (opcode == FREYA_OPCODE_SUB_INT) {
                EMIT(&gen, 0x48, 0x29, 0xc8);
            } else {
                EMIT(&gen, 0x48, 0x0f, 0xaf, 0xc1);
            }
            emit_cond_error(&gen, 0x80, FREYA_JIT_ERROR_OVERFLOW, offset);
            push_rax(&gen);
            break;
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
            pop_rcx(&gen);
            pop_rax(&gen);
            EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc9); /* movq xmm1, rcx */
            EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0); /* movq xmm0, rax */
            if (opcode == FREYA_OPCODE_DIV_FLOAT) {
                size_t jp_pos;
                EMIT(&gen, 0x0f, 0x57, 0xd2);         /* xorps xmm2, xmm2 */
                EMIT(&gen, 0x66, 0x0f, 0x2e, 0xca);   /* ucomisd xmm1, xmm2 */
                EMIT(&gen, 0x0f, 0x8a);               /* jp ok (NaN) */
                jp_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                emit_cond_error(&gen, 0x84,
                                FREYA_JIT_ERROR_DIVISION_BY_ZERO, offset);
                freya_emit_patch_rel32(&gen.code, jp_pos, gen.code.count);
            }
            if (opcode == FREYA_OPCODE_ADD_FLOAT) {
                EMIT(&gen, 0xf2, 0x0f, 0x58, 0xc1);
            } else if (opcode == FREYA_OPCODE_SUB_FLOAT) {
                EMIT(&gen, 0xf2, 0x0f, 0x5c, 0xc1);
            } else if (opcode == FREYA_OPCODE_MUL_FLOAT) {
                EMIT(&gen, 0xf2, 0x0f, 0x59, 0xc1);
            } else {
                EMIT(&gen, 0xf2, 0x0f, 0x5e, 0xc1);
            }
            EMIT(&gen, 0x66, 0x48, 0x0f, 0x7e, 0xc0); /* movq rax, xmm0 */
            push_rax(&gen);
            break;
        case FREYA_OPCODE_DIV_INT:
        case FREYA_OPCODE_MOD_INT: {
            size_t jne1, jne2, done_pos = 0;
            pop_rcx(&gen);
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0x85, 0xc9);     /* test rcx, rcx */
            emit_cond_error(&gen, 0x84,
                            opcode == FREYA_OPCODE_DIV_INT
                                ? FREYA_JIT_ERROR_DIVISION_BY_ZERO
                                : FREYA_JIT_ERROR_MODULO_BY_ZERO,
                            offset);
            EMIT(&gen, 0x48, 0xba);           /* mov rdx, INT64_MIN */
            freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
            EMIT(&gen, 0x48, 0x39, 0xd0);     /* cmp rax, rdx */
            EMIT(&gen, 0x0f, 0x85);           /* jne ok */
            jne1 = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            EMIT(&gen, 0x48, 0x83, 0xf9, 0xff); /* cmp rcx, -1 */
            EMIT(&gen, 0x0f, 0x85);           /* jne ok */
            jne2 = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            if (opcode == FREYA_OPCODE_DIV_INT) {
                emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW, offset);
            } else {
                EMIT(&gen, 0x31, 0xc0);       /* xor eax, eax */
                EMIT(&gen, 0xe9);             /* jmp done */
                done_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
            }
            freya_emit_patch_rel32(&gen.code, jne1, gen.code.count);
            freya_emit_patch_rel32(&gen.code, jne2, gen.code.count);
            EMIT(&gen, 0x48, 0x99);           /* cqo */
            EMIT(&gen, 0x48, 0xf7, 0xf9);     /* idiv rcx */
            if (opcode == FREYA_OPCODE_MOD_INT) {
                EMIT(&gen, 0x48, 0x89, 0xd0); /* mov rax, rdx */
                freya_emit_patch_rel32(&gen.code, done_pos,
                                       gen.code.count);
            }
            push_rax(&gen);
            break;
        }
        case FREYA_OPCODE_NEG_INT: {
            size_t jne_pos;
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0xba);
            freya_emit_u64(&gen.code, (uint64_t)INT64_MIN);
            EMIT(&gen, 0x48, 0x39, 0xd0);     /* cmp rax, rdx */
            EMIT(&gen, 0x0f, 0x85);
            jne_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            emit_error_stub(&gen, FREYA_JIT_ERROR_OVERFLOW, offset);
            freya_emit_patch_rel32(&gen.code, jne_pos, gen.code.count);
            EMIT(&gen, 0x48, 0xf7, 0xd8);     /* neg rax */
            push_rax(&gen);
            break;
        }
        case FREYA_OPCODE_BIT_AND_INT:
        case FREYA_OPCODE_BIT_OR_INT:
        case FREYA_OPCODE_BIT_XOR_INT:
            pop_rcx(&gen);
            pop_rax(&gen);
            if (opcode == FREYA_OPCODE_BIT_AND_INT) {
                EMIT(&gen, 0x48, 0x21, 0xc8); /* and rax, rcx */
            } else if (opcode == FREYA_OPCODE_BIT_OR_INT) {
                EMIT(&gen, 0x48, 0x09, 0xc8); /* or rax, rcx */
            } else {
                EMIT(&gen, 0x48, 0x31, 0xc8); /* xor rax, rcx */
            }
            push_rax(&gen);
            break;
        case FREYA_OPCODE_SHL_INT:
        case FREYA_OPCODE_SHR_INT:
            pop_rcx(&gen);
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0x83, 0xf9, 0x40); /* cmp rcx, 64 */
            emit_cond_error(&gen, 0x83, FREYA_JIT_ERROR_SHIFT, offset);
            if (opcode == FREYA_OPCODE_SHL_INT) {
                EMIT(&gen, 0x48, 0xd3, 0xe0); /* shl rax, cl */
            } else {
                EMIT(&gen, 0x48, 0xd3, 0xf8); /* sar rax, cl */
            }
            push_rax(&gen);
            break;
        case FREYA_OPCODE_BIT_NOT_INT:
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0xf7, 0xd0); /* not rax */
            push_rax(&gen);
            break;
        case FREYA_OPCODE_NEG_FLOAT:
            pop_rax(&gen);
            emit_mov_rcx_imm64(&gen, UINT64_C(0x8000000000000000));
            EMIT(&gen, 0x48, 0x31, 0xc8);     /* xor rax, rcx */
            push_rax(&gen);
            break;
        case FREYA_OPCODE_NOT:
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0x85, 0xc0);     /* test rax, rax */
            EMIT(&gen, 0x0f, 0x94, 0xc0);     /* sete al */
            EMIT(&gen, 0x0f, 0xb6, 0xc0);     /* movzx eax, al */
            push_rax(&gen);
            break;
        case FREYA_OPCODE_EQ_INT:
        case FREYA_OPCODE_NE_INT:
        case FREYA_OPCODE_LT_INT:
        case FREYA_OPCODE_LE_INT:
        case FREYA_OPCODE_GT_INT:
        case FREYA_OPCODE_GE_INT:
        case FREYA_OPCODE_EQ_BOOL:
        case FREYA_OPCODE_NE_BOOL: {
            uint8_t cc = 0x94;
            pop_rcx(&gen);
            pop_rax(&gen);
            EMIT(&gen, 0x48, 0x39, 0xc8);     /* cmp rax, rcx */
            switch (opcode) {
            case FREYA_OPCODE_EQ_INT:
            case FREYA_OPCODE_EQ_BOOL: cc = 0x94; break;
            case FREYA_OPCODE_NE_INT:
            case FREYA_OPCODE_NE_BOOL: cc = 0x95; break;
            case FREYA_OPCODE_LT_INT: cc = 0x9c; break;
            case FREYA_OPCODE_LE_INT: cc = 0x9e; break;
            case FREYA_OPCODE_GT_INT: cc = 0x9f; break;
            default: cc = 0x9d; break;
            }
            EMIT(&gen, 0x0f, cc, 0xc0);       /* setcc al */
            EMIT(&gen, 0x0f, 0xb6, 0xc0);
            push_rax(&gen);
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
            EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc9);
            EMIT(&gen, 0x66, 0x48, 0x0f, 0x6e, 0xc0);
            EMIT(&gen, 0x66, 0x0f, 0x2e, 0xc1); /* ucomisd xmm0, xmm1 */
            switch (opcode) {
            case FREYA_OPCODE_EQ_FLOAT: cc = 0x94; break;
            case FREYA_OPCODE_NE_FLOAT: cc = 0x95; break;
            case FREYA_OPCODE_LT_FLOAT: cc = 0x92; break;
            case FREYA_OPCODE_LE_FLOAT: cc = 0x96; break;
            case FREYA_OPCODE_GT_FLOAT: cc = 0x97; break;
            default: cc = 0x93; break;
            }
            EMIT(&gen, 0x0f, cc, 0xc0);       /* setcc al */
            if (opcode == FREYA_OPCODE_NE_FLOAT) {
                EMIT(&gen, 0x0f, 0x9a, 0xc1); /* setp cl (NaN) */
                EMIT(&gen, 0x08, 0xc8);       /* or al, cl */
            } else if (opcode != FREYA_OPCODE_GT_FLOAT) {
                EMIT(&gen, 0x0f, 0x9b, 0xc1); /* setnp cl */
                EMIT(&gen, 0x20, 0xc8);       /* and al, cl */
            }
            EMIT(&gen, 0x0f, 0xb6, 0xc0);
            push_rax(&gen);
            break;
        }
        case FREYA_OPCODE_JUMP: {
            int64_t target = (int64_t)offset + 5 +
                             freya_jit_read_i32(chunk, offset + 1);
            EMIT(&gen, 0xe9);
            emit_jump_to(&gen, (size_t)target);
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
                EMIT(&gen, 0x49, 0x8b, 0x44, 0x24, 0xf8);
            }
            EMIT(&gen, 0x48, 0x85, 0xc0);     /* test rax, rax */
            EMIT(&gen, 0x0f,
                 opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP ? 0x85 : 0x84);
            emit_jump_to(&gen, (size_t)target);
            break;
        }
        case FREYA_OPCODE_CALL: {
            uint16_t callee = freya_jit_read_u16(chunk, offset + 1);
            uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
            size_t jne_pos;
            if (argc == 0) {
                EMIT(&gen, 0x49, 0x89, 0xe6); /* mov rsi, r12 */
            } else {
                EMIT(&gen, 0x49, 0x8d, 0xb4, 0x24); /* lea rsi,[r12-n] */
                freya_emit_u32(&gen.code,
                               (uint32_t)(-(int32_t)(argc * 8)));
            }
            EMIT(&gen, 0x48, 0x89, 0xdf);     /* mov rdi, rbx */
            EMIT(&gen, 0xba);                 /* mov edx, callee */
            freya_emit_u32(&gen.code, callee);
            EMIT(&gen, 0xb9);                 /* mov ecx, caller */
            freya_emit_u32(&gen.code, (uint32_t)function_index);
            EMIT(&gen, 0x41, 0xb8);           /* mov r8d, offset */
            freya_emit_u32(&gen.code, (uint32_t)offset);
            emit_mov_rax_imm64(
                &gen, (uint64_t)(uintptr_t)&freya_jit_call_helper);
            EMIT(&gen, 0xff, 0xd0);           /* call rax */
            EMIT(&gen, 0x83, 0x7b, 0x08, 0x00); /* cmp [rbx+8], 0 */
            EMIT(&gen, 0x0f, 0x85);           /* jne propagate */
            jne_pos = gen.code.count;
            freya_emit_u32(&gen.code, 0);
            if (argc > 0) {
                EMIT(&gen, 0x49, 0x81, 0xec); /* sub r12, argc*8 */
                freya_emit_u32(&gen.code, (uint32_t)(argc * 8));
            }
            push_rax(&gen);
            {
                size_t over_pos;
                EMIT(&gen, 0xe9);
                over_pos = gen.code.count;
                freya_emit_u32(&gen.code, 0);
                freya_emit_patch_rel32(&gen.code, jne_pos,
                                       gen.code.count);
                EMIT(&gen, 0x31, 0xc0);       /* xor eax, eax */
                EMIT(&gen, 0xe9);
                emit_jump_to(&gen, SIZE_MAX);
                freya_emit_patch_rel32(&gen.code, over_pos,
                                       gen.code.count);
            }
            break;
        }
        case FREYA_OPCODE_RETURN:
            pop_rax(&gen);
            EMIT(&gen, 0xe9);
            emit_jump_to(&gen, SIZE_MAX);
            break;
        default:
            break; /* eligibility proved this unreachable */
        }
    }
    /* Epilogue. */
    {
        size_t epilogue = gen.code.count;
        EMIT(&gen, 0x48, 0x8d, 0x65, 0xf0);   /* lea rsp, [rbp-16] */
        EMIT(&gen, 0x41, 0x5c);               /* pop r12 */
        EMIT(&gen, 0x5b);                     /* pop rbx */
        EMIT(&gen, 0x5d);                     /* pop rbp */
        EMIT(&gen, 0xc3);                     /* ret */
        for (i = 0; i < gen.patch_count; i++) {
            size_t target = gen.patches[i].target_bc == SIZE_MAX
                                ? epilogue
                                : (size_t)gen.native_offsets[
                                      gen.patches[i].target_bc];
            freya_emit_patch_rel32(&gen.code, gen.patches[i].pos,
                                   target);
        }
    }
    code = (FreyaJitCode *)calloc(1, sizeof *code);
    if (code == NULL) {
        freya_emit_free(&gen.code);
        free(gen.patches);
        free(gen.native_offsets);
        return NULL;
    }
    page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        page_size = 4096;
    }
    map_size = (gen.code.count + (size_t)page_size - 1) &
               ~((size_t)page_size - 1);
    /* W^X: map writable, copy, then flip to read-execute. The pages
       are never writable and executable at the same time. */
    base = mmap(NULL, map_size, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
        free(code);
        freya_emit_free(&gen.code);
        free(gen.patches);
        free(gen.native_offsets);
        return NULL;
    }
    memcpy(base, gen.code.bytes, gen.code.count);
    if (mprotect(base, map_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(base, map_size);
        free(code);
        freya_emit_free(&gen.code);
        free(gen.patches);
        free(gen.native_offsets);
        return NULL;
    }
    __builtin___clear_cache((char *)base,
                            (char *)base + gen.code.count);
    code->base = base;
    code->size = map_size;
    memcpy(&code->entry, &base, sizeof code->entry);
    freya_emit_free(&gen.code);
    free(gen.patches);
    free(gen.native_offsets);
    return code;
}

#else

FreyaJitCode *freya_jit_compile(const FreyaCompiledProgram *program,
                                size_t function_index) {
    (void)program;
    (void)function_index;
    return NULL;
}

#endif

FreyaJitEntry freya_jit_code_entry(const FreyaJitCode *code) {
    return code == NULL ? NULL : code->entry;
}

void freya_jit_code_free(FreyaJitCode *code) {
    if (code == NULL) {
        return;
    }
#if FREYA_JIT_X86_64
    if (code->base != NULL) {
        munmap(code->base, code->size);
    }
#endif
    free(code);
}
