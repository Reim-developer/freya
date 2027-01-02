#include "freya/bytecode.h"

#include <stdlib.h>

/* Operand layout for every opcode, including the variable-length
   BUILD_STRUCT and STORE_PATH forms whose trailing operand count is
   read from the instruction itself. Callers must not decode lengths
   anywhere else: eligibility, emission, and the disassembler all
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
    case FREYA_OPCODE_DEFER_PUSH:
    case FREYA_OPCODE_DEFER_RUN:
    case FREYA_OPCODE_STORE_RAW_LOCAL:
    case FREYA_OPCODE_TAKE_LOCAL:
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
    case FREYA_OPCODE_CALL_DYNAMIC:
        length = 6;
        break;
    case FREYA_OPCODE_BUILD_STRING:
        if (offset + 3 > chunk->count) {
            return 0;
        }
        /* u16 count, count + 1 literal indexes, count
           width/precision pairs. */
        length = 5 + (size_t)freya_bytecode_read_u16(chunk, offset + 1) * 6;
        break;
    case FREYA_OPCODE_MAKE_DYNAMIC:
        if (offset + 4 > chunk->count) {
            return 0;
        }
        length = 4 + (size_t)freya_bytecode_read_u16(chunk, offset + 2) * 2;
        break;
    case FREYA_OPCODE_CALL_CORE_METHOD: {
        uint16_t aux;
        length = 9;
        if (offset + length > chunk->count) {
            return 0;
        }
        aux = freya_bytecode_read_u16(chunk, offset + 7);
        if (aux & FREYA_CORE_AUX_SORT_PLACE) {
            /* Trailing receiver place: root local, step
               count, path steps, one index local per index
               step. */
            size_t steps;
            size_t i;
            size_t indexes = 0;
            if (offset + length + 4 > chunk->count) {
                return 0;
            }
            steps = freya_bytecode_read_u16(chunk, offset + 11);
            if (offset + length + 4 + steps * 3 > chunk->count) {
                return 0;
            }
            for (i = 0; i < steps; i++) {
                indexes +=
                    chunk->code[offset + 13 + i * 3] == 1;
            }
            length += 4 + steps * 3 + indexes * 2;
        }
        break;
    }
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
    case FREYA_OPCODE_BUILD_STRUCT_FUSED: {
        size_t count;
        if (offset + 5 > chunk->count) {
            return 0;
        }
        count = freya_bytecode_read_u16(chunk, offset + 3);
        if (offset + 7 + count * 2 > chunk->count) {
            return 0;
        }
        /* Structure, count, field indexes, fused count,
           then position/enum/variant per fused field. */
        length = 7 + count * 2 +
                 (size_t)freya_bytecode_read_u16(
                     chunk, offset + 5 + count * 2) *
                     6;
        break;
    }
    case FREYA_OPCODE_BUILD_TUPLE_FUSED:
    case FREYA_OPCODE_BUILD_ARRAY_FUSED:
        if (offset + 5 > chunk->count) {
            return 0;
        }
        /* Count, fused count, then
           position/enum/variant per fused element. */
        length = 5 + (size_t)freya_bytecode_read_u16(
                         chunk, offset + 3) *
                         6;
        break;
    case FREYA_OPCODE_BUILD_ENUM_FUSED: {
        size_t count;
        size_t fields;
        if (offset + 9 > chunk->count) {
            return 0;
        }
        /* Enumeration, variant, payload structure or
           0xFFFF for a tuple payload, count, the field
           indexes of a structure payload, fused count,
           then position/enum/variant per fused field
           or element. */
        count = freya_bytecode_read_u16(chunk, offset + 7);
        fields =
            freya_bytecode_read_u16(chunk, offset + 5) == 0xFFFFu
                ? 0
                : count * 2;
        if (offset + 11 + fields > chunk->count) {
            return 0;
        }
        length = 11 + fields +
                 (size_t)freya_bytecode_read_u16(
                     chunk, offset + 9 + fields) *
                     6;
        break;
    }
    case FREYA_OPCODE_STORE_PATH:
    case FREYA_OPCODE_LOAD_REFERENCE_PATH:
    case FREYA_OPCODE_STORE_PATH_RAW:
    case FREYA_OPCODE_LOAD_PATH:
    case FREYA_OPCODE_TAKE_PATH:
    case FREYA_OPCODE_ENUM_TAG_PATH:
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

void freya_compiled_program_free(FreyaCompiledProgram *program) {
    size_t i;
    size_t j;
    if (program == NULL) {
        return;
    }
    for (i = 0; i < program->function_count; i++) {
        FreyaChunk *chunk = &program->functions[i].chunk;
        for (j = 0; j < chunk->constant_count; j++) {
            freya_value_release(chunk->constants[j]);
        }
        free(program->functions[i].param_kinds);
        free(program->functions[i].debug_locals);
        free(chunk->constants);
        free(chunk->code);
        free(chunk->spans);
    }
    free(program->functions);
    free(program->tests);
    free(program->structs);
    free(program->enums);
    free(program->reflect_descriptors);
    free(program);
}

const char *freya_opcode_name(FreyaOpcode opcode) {
    static const char *names[] = {
#define FREYA_OPCODE_NAME(name, operand) #name,
        FREYA_OPCODES(FREYA_OPCODE_NAME)
#undef FREYA_OPCODE_NAME
    };
    if (opcode < 0 || opcode >= FREYA_OPCODE_COUNT) {
        return "?";
    }
    return names[opcode];
}

