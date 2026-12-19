#include "jit/jit.h"

#include <stdlib.h>

#include "jit/internal.h"

static int scalar_kind(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_INT || kind == FREYA_TYPE_FLOAT ||
           kind == FREYA_TYPE_BOOL || kind == FREYA_TYPE_VOID;
}

int freya_jit_scalar_signature(const FreyaCompiledFunction *function) {
    size_t i;
    if (!scalar_kind(function->return_kind)) {
        return 0;
    }
    for (i = 0; i < function->arity; i++) {
        if (!scalar_kind(function->param_kinds[i]) ||
            function->param_kinds[i] == FREYA_TYPE_VOID) {
            return 0;
        }
    }
    return 1;
}

/* Operand byte count after the opcode, or -1 for variable-length
   forms the JIT never accepts. */
int freya_jit_operand_length(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_CONST:
    case FREYA_OPCODE_LOAD_LOCAL:
    case FREYA_OPCODE_STORE_LOCAL:
    case FREYA_OPCODE_RELEASE_LOCAL:
    case FREYA_OPCODE_INC_LOCAL:
    case FREYA_OPCODE_BUILD_ARRAY:
    case FREYA_OPCODE_BUILD_TUPLE:
    case FREYA_OPCODE_FIELD_LOAD:
    case FREYA_OPCODE_LOAD_RAW_LOCAL:
    case FREYA_OPCODE_CALL_VALUE:
    case FREYA_OPCODE_ITER_NEXT:
    case FREYA_OPCODE_CALL_BUILTIN:
        return 2;
    case FREYA_OPCODE_JUMP:
    case FREYA_OPCODE_JUMP_IF_FALSE:
    case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
    case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
        return 4;
    case FREYA_OPCODE_CALL:
    case FREYA_OPCODE_MAKE_CLOSURE:
    case FREYA_OPCODE_CALL_STD:
        return 4;
    case FREYA_OPCODE_MAKE_ITERATOR:
        return 3;
    case FREYA_OPCODE_CALL_CORE_METHOD:
        return 8;
    case FREYA_OPCODE_BUILD_STRUCT:
    case FREYA_OPCODE_STORE_PATH:
    case FREYA_OPCODE_BUILD_ENUM:
    case FREYA_OPCODE_CALL_METHOD:
        return -1;
    case FREYA_OPCODE_SLICE_ARRAY:
    case FREYA_OPCODE_SLICE_STRING:
    case FREYA_OPCODE_BUILD_RANGE:
        return 1;
    default:
        return 0;
    }
}

uint16_t freya_jit_read_u16(const FreyaChunk *chunk, size_t offset) {
    return (uint16_t)(chunk->code[offset] |
                      ((uint16_t)chunk->code[offset + 1] << 8));
}

int32_t freya_jit_read_i32(const FreyaChunk *chunk, size_t offset) {
    uint32_t encoded = (uint32_t)chunk->code[offset] |
                       ((uint32_t)chunk->code[offset + 1] << 8) |
                       ((uint32_t)chunk->code[offset + 2] << 16) |
                       ((uint32_t)chunk->code[offset + 3] << 24);
    return (int32_t)encoded;
}

int freya_jit_eligible(const FreyaCompiledProgram *program,
                       size_t function_index, size_t *max_stack_out) {
#if !FREYA_JIT_X86_64
    (void)program;
    (void)function_index;
    (void)max_stack_out;
    return 0;
#else
    const FreyaCompiledFunction *function =
        &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    uint8_t *boundary;
    size_t ip = 0;
    long depth = 0;
    size_t max_depth = 0;
    int saw_return = 0;
    if (!freya_jit_scalar_signature(function) || function->arity > 1024 ||
        function->max_locals > 4096 || chunk->count == 0) {
        return 0;
    }
    boundary = (uint8_t *)calloc(chunk->count, 1);
    if (boundary == NULL) {
        return 0;
    }
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        int length = freya_jit_operand_length(opcode);
        boundary[ip] = 1;
        if (opcode >= FREYA_OPCODE_COUNT || length < 0 ||
            ip + 1 + (size_t)length > chunk->count) {
            free(boundary);
            return 0;
        }
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            uint16_t index = freya_jit_read_u16(chunk, ip + 1);
            FreyaTypeKind kind;
            if (index >= chunk->constant_count) {
                free(boundary);
                return 0;
            }
            kind = chunk->constants[index].kind;
            if (kind != FREYA_TYPE_INT && kind != FREYA_TYPE_FLOAT &&
                kind != FREYA_TYPE_BOOL) {
                free(boundary);
                return 0;
            }
            depth++;
            break;
        }
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_TRUE:
        case FREYA_OPCODE_FALSE:
        case FREYA_OPCODE_DUP:
            depth++;
            break;
        case FREYA_OPCODE_LOAD_LOCAL:
            if (freya_jit_read_u16(chunk, ip + 1) >= function->max_locals) {
                free(boundary);
                return 0;
            }
            depth++;
            break;
        case FREYA_OPCODE_STORE_LOCAL:
            if (freya_jit_read_u16(chunk, ip + 1) >= function->max_locals) {
                free(boundary);
                return 0;
            }
            depth--;
            break;
        case FREYA_OPCODE_RELEASE_LOCAL:
        case FREYA_OPCODE_INC_LOCAL:
            if (freya_jit_read_u16(chunk, ip + 1) >= function->max_locals) {
                free(boundary);
                return 0;
            }
            break;
        case FREYA_OPCODE_POP:
        case FREYA_OPCODE_JUMP_IF_FALSE:
            depth--;
            break;
        case FREYA_OPCODE_ADD_INT:
        case FREYA_OPCODE_SUB_INT:
        case FREYA_OPCODE_MUL_INT:
        case FREYA_OPCODE_DIV_INT:
        case FREYA_OPCODE_MOD_INT:
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_EQ_INT:
        case FREYA_OPCODE_NE_INT:
        case FREYA_OPCODE_LT_INT:
        case FREYA_OPCODE_LE_INT:
        case FREYA_OPCODE_GT_INT:
        case FREYA_OPCODE_GE_INT:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT:
        case FREYA_OPCODE_EQ_BOOL:
        case FREYA_OPCODE_NE_BOOL:
        case FREYA_OPCODE_BIT_AND_INT:
        case FREYA_OPCODE_BIT_OR_INT:
        case FREYA_OPCODE_BIT_XOR_INT:
        case FREYA_OPCODE_SHL_INT:
        case FREYA_OPCODE_SHR_INT:
            depth--;
            break;
        case FREYA_OPCODE_BIT_NOT_INT:
        case FREYA_OPCODE_NEG_INT:
        case FREYA_OPCODE_NEG_FLOAT:
        case FREYA_OPCODE_NOT:
        case FREYA_OPCODE_JUMP:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
            break;
        case FREYA_OPCODE_CALL: {
            uint16_t callee = freya_jit_read_u16(chunk, ip + 1);
            uint16_t argc = freya_jit_read_u16(chunk, ip + 3);
            if (callee >= program->function_count ||
                argc != program->functions[callee].arity ||
                !freya_jit_scalar_signature(&program->functions[callee])) {
                free(boundary);
                return 0;
            }
            depth -= (long)argc - 1;
            break;
        }
        case FREYA_OPCODE_RETURN:
            saw_return = 1;
            depth--;
            break;
        default:
            free(boundary);
            return 0;
        }
        if (depth < 0) {
            free(boundary);
            return 0;
        }
        if ((size_t)depth > max_depth) {
            max_depth = (size_t)depth;
        }
        ip += 1 + (size_t)length;
    }
    /* Jump targets must land on instruction boundaries. */
    ip = 0;
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        if (opcode == FREYA_OPCODE_JUMP ||
            opcode == FREYA_OPCODE_JUMP_IF_FALSE ||
            opcode == FREYA_OPCODE_JUMP_IF_FALSE_KEEP ||
            opcode == FREYA_OPCODE_JUMP_IF_TRUE_KEEP) {
            int64_t target =
                (int64_t)ip + 5 + freya_jit_read_i32(chunk, ip + 1);
            if (target < 0 || target >= (int64_t)chunk->count ||
                !boundary[target]) {
                free(boundary);
                return 0;
            }
        }
        ip += 1 + (size_t)freya_jit_operand_length(opcode);
    }
    free(boundary);
    if (!saw_return || function->max_locals + max_depth > 8192) {
        return 0;
    }
    if (max_stack_out != NULL) {
        *max_stack_out = max_depth;
    }
    return 1;
#endif
}

