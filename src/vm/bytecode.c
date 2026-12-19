#include "vm/bytecode.h"

/* Operand layout for every opcode, including the variable-length
   BUILD_STRUCT and STORE_PATH forms whose trailing operand count is
   read from the instruction itself. Callers must not decode lengths
   anywhere else: eligibility, codegen, and the disassembler all
   advance by this function, so they cannot disagree about where an
   instruction boundary is. */

uint16_t freya_bytecode_read_u16(const FreyaChunk *chunk, size_t offset) {
    return (uint16_t)(chunk->code[offset] |
                      ((uint16_t)chunk->code[offset + 1] << 8));
}

int32_t freya_bytecode_read_i32(const FreyaChunk *chunk, size_t offset) {
    uint32_t encoded = (uint32_t)chunk->code[offset] |
                       ((uint32_t)chunk->code[offset + 1] << 8) |
                       ((uint32_t)chunk->code[offset + 2] << 16) |
                       ((uint32_t)chunk->code[offset + 3] << 24);
    return (int32_t)encoded;
}

size_t freya_bytecode_instruction_length(const FreyaChunk *chunk,
                                         size_t offset) {
    size_t length;
    FreyaOpcode opcode;
    if (offset >= chunk->count) {
        return 0;
    }
    opcode = (FreyaOpcode)chunk->code[offset];
    switch (opcode) {
    case FREYA_OPCODE_CONST:
    case FREYA_OPCODE_LOAD_LOCAL:
    case FREYA_OPCODE_STORE_LOCAL:
    case FREYA_OPCODE_RELEASE_LOCAL:
    case FREYA_OPCODE_INC_LOCAL:
    case FREYA_OPCODE_BUILD_ARRAY:
    case FREYA_OPCODE_FIELD_LOAD:
    case FREYA_OPCODE_LOAD_RAW_LOCAL:
    case FREYA_OPCODE_CALL_VALUE:
    case FREYA_OPCODE_ITER_NEXT:
    case FREYA_OPCODE_BUILD_TUPLE:
    case FREYA_OPCODE_CALL_BUILTIN:
        length = 3;
        break;
    case FREYA_OPCODE_JUMP:
    case FREYA_OPCODE_JUMP_IF_FALSE:
    case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
    case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
    case FREYA_OPCODE_CALL:
    case FREYA_OPCODE_MAKE_CLOSURE:
    case FREYA_OPCODE_CALL_STD:
    case FREYA_OPCODE_BUILD_ENUM:
    case FREYA_OPCODE_FORMAT_VALUE:
        length = 5;
        break;
    case FREYA_OPCODE_CALL_METHOD:
        length = 7;
        break;
    case FREYA_OPCODE_CALL_CORE_METHOD:
        length = 9;
        break;
    case FREYA_OPCODE_MAKE_ITERATOR:
    case FREYA_OPCODE_BUILD_COLLECTION:
        length = 4;
        break;
    case FREYA_OPCODE_SLICE_ARRAY:
    case FREYA_OPCODE_SLICE_STRING:
    case FREYA_OPCODE_BUILD_RANGE:
        length = 2;
        break;
    case FREYA_OPCODE_BUILD_STRUCT:
        if (offset + 5 > chunk->count) {
            return 0;
        }
        length = 5 + (size_t)freya_bytecode_read_u16(chunk, offset + 3) * 2;
        break;
    case FREYA_OPCODE_STORE_PATH:
        if (offset + 5 > chunk->count) {
            return 0;
        }
        length = 5 + (size_t)freya_bytecode_read_u16(chunk, offset + 3) * 3;
        break;
    default:
        if (opcode >= FREYA_OPCODE_COUNT) {
            return 0;
        }
        length = 1;
        break;
    }
    return offset + length <= chunk->count ? length : 0;
}
