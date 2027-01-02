#include "freya/vm.h"

#include "freya/bytecode.h"

#include <string.h>

static uint16_t peek_u16(const FreyaChunk *chunk, size_t offset) {
    return (uint16_t)(chunk->code[offset] |
                      ((uint16_t)chunk->code[offset + 1] << 8));
}

static int32_t peek_i32(const FreyaChunk *chunk, size_t offset) {
    uint32_t encoded = (uint32_t)chunk->code[offset] |
                       ((uint32_t)chunk->code[offset + 1] << 8) |
                       ((uint32_t)chunk->code[offset + 2] << 16) |
                       ((uint32_t)chunk->code[offset + 3] << 24);
    return (int32_t)encoded;
}

static void print_constant(const FreyaValue *value, FILE *out) {
    switch (value->kind) {
    case FREYA_TYPE_INTEGER:
        fprintf(out, "%lld", (long long)value->integer_value);
        break;
    case FREYA_TYPE_FLOAT:
        fprintf(out, "%.15g", value->float_value);
        break;
    case FREYA_TYPE_BOOLEAN:
        fputs(value->boolean_value ? "true" : "false", out);
        break;
    case FREYA_TYPE_STRING: {
        size_t i;
        fputc('"', out);
        for (i = 0; i < value->string->length; i++) {
            char escaped[5];
            size_t count = freya_escape_byte(
                (unsigned char)value->string->data[i], 0, escaped);
            fwrite(escaped, 1, count, out);
        }
        fputc('"', out);
        break;
    }
    default:
        fputs("void", out);
        break;
    }
}

static const char *builtin_name(uint8_t builtin) {
    switch (builtin) {
    case FREYA_BUILTIN_PRINT:
        return "print";
    case FREYA_BUILTIN_LEN:
        return "len";
    case FREYA_BUILTIN_INTEGER:
        return "integer";
    case FREYA_BUILTIN_FLOAT:
        return "float";
    case FREYA_BUILTIN_ASSERT: return "assert";
    case FREYA_BUILTIN_ABS_INTEGER: return "abs_integer";
    case FREYA_BUILTIN_ABS_FLOAT: return "abs_float";
    case FREYA_BUILTIN_MIN_INTEGER: return "min_integer";
    case FREYA_BUILTIN_MIN_FLOAT: return "min_float";
    case FREYA_BUILTIN_MAX_INTEGER: return "max_integer";
    case FREYA_BUILTIN_MAX_FLOAT: return "max_float";
    case FREYA_BUILTIN_SQRT: return "sqrt";
    case FREYA_BUILTIN_FLOOR: return "floor";
    case FREYA_BUILTIN_CEIL: return "ceil";
    case FREYA_BUILTIN_POW_FLOAT: return "pow";
    case FREYA_BUILTIN_I32: return "i32";
    case FREYA_BUILTIN_U32: return "u32";
    case FREYA_BUILTIN_U64: return "u64";
    case FREYA_BUILTIN_F32: return "f32";
    case FREYA_BUILTIN_CHARACTER: return "character";
    case FREYA_BUILTIN_ASSERT_EQ: return "assert_eq";
    case FREYA_BUILTIN_ASSERT_NE: return "assert_ne";
    case FREYA_BUILTIN_ASSERT_TRUE: return "assert_true";
    case FREYA_BUILTIN_ASSERT_FALSE: return "assert_false";
    case FREYA_BUILTIN_PANIC: return "panic";
    default:
        return "?";
    }
}

void freya_disasm(const FreyaCompiledProgram *program, FILE *out) {
    size_t f;
    for (f = 0; f < program->function_count; f++) {
        const FreyaCompiledFunction *function = &program->functions[f];
        const FreyaChunk *chunk = &function->chunk;
        size_t offset = 0;
        fprintf(out, "function %s/%zu locals=%zu:\n", function->name,
                function->arity, function->max_locals);
        while (offset < chunk->count) {
            size_t start = offset;
            size_t length =
                freya_bytecode_instruction_length(chunk, offset);
            FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset++];
            fprintf(out, "  %04zu %-20s", start, freya_opcode_name(opcode));
            switch (opcode) {
            case FREYA_OPCODE_CONST: {
                uint16_t index = peek_u16(chunk, offset);
                fprintf(out, " %u ; ", index);
                print_constant(&chunk->constants[index], out);
                break;
            }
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
            case FREYA_OPCODE_DEFER_PUSH:
            case FREYA_OPCODE_DEFER_RUN:
            case FREYA_OPCODE_TAKE_LOCAL:
                fprintf(out, " %u", peek_u16(chunk, offset));
                break;
            case FREYA_OPCODE_JUMP:
            case FREYA_OPCODE_JUMP_IF_FALSE:
            case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
            case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
                int32_t jump = peek_i32(chunk, offset);
                fprintf(out, " %04zu",
                        (size_t)((int64_t)offset + 4 + jump));
                break;
            }
            case FREYA_OPCODE_CALL: {
                uint16_t index = peek_u16(chunk, offset);
                uint16_t argc = peek_u16(chunk, offset + 2);
                fprintf(out, " %s/%u", program->functions[index].name, argc);
                break;
            }
            case FREYA_OPCODE_CALL_BUILTIN:
                fprintf(out, " %s/%u", builtin_name(chunk->code[offset]),
                        chunk->code[offset + 1]);
                break;
            case FREYA_OPCODE_MAKE_CLOSURE: {
                uint16_t index = peek_u16(chunk, offset);
                uint16_t captures = peek_u16(chunk, offset + 2);
                fprintf(out, " %s captures=%u",
                        program->functions[index].name, captures);
                break;
            }
            case FREYA_OPCODE_MAKE_ITERATOR:
                fprintf(out, " kind=%u aux=%u", chunk->code[offset],
                        peek_u16(chunk, offset + 1));
                break;
            case FREYA_OPCODE_CALL_STD: {
                static const char *const std_names[] = {
                    "none",       "read_file", "write_file", "read_line",
                    "args",       "env",       "time_now",   "sleep_ms",
                    "random_seed", "random_integer", "exit",
                    "string_from_bytes", "json_parse", "json_stringify",
                    "read_text_file", "write_text_file",
                    "reflect_type_names", "reflect_type_info",
                    "reflect_type_name", "reflect_get_field",
                    "reflect_call_dynamic", "reflect_to_json",
                    "reflect_from_json"};
                unsigned id = chunk->code[offset];
                fprintf(out, " std.%s/%u enumeration=%u",
                        id < sizeof std_names / sizeof std_names[0]
                            ? std_names[id]
                            : "?",
                        chunk->code[offset + 1],
                        peek_u16(chunk, offset + 2));
                break;
            }
            case FREYA_OPCODE_CALL_CORE_METHOD: {
                uint16_t aux = peek_u16(chunk, offset + 6);
                fprintf(out, " method=%u argc=%u writeback=%u aux=%u",
                        peek_u16(chunk, offset), peek_u16(chunk, offset + 2),
                        peek_u16(chunk, offset + 4), aux);
                if (aux & FREYA_CORE_AUX_SORT_PLACE) {
                    uint16_t root = peek_u16(chunk, offset + 8);
                    uint16_t count = peek_u16(chunk, offset + 10);
                    size_t i;
                    size_t index_at = offset + 12 + (size_t)count * 3;
                    fprintf(out, " place=local %u steps=[", root);
                    for (i = 0; i < count; i++) {
                        uint8_t kind =
                            chunk->code[offset + 12 + i * 3];
                        uint16_t field = peek_u16(
                            chunk, offset + 12 + i * 3 + 1);
                        if (kind == 1) {
                            fprintf(out, "%sindex local %u",
                                    i == 0 ? "" : " ",
                                    peek_u16(chunk, index_at));
                            index_at += 2;
                        } else if (kind == 2) {
                            fprintf(out, "%spayload",
                                    i == 0 ? "" : " ");
                        } else {
                            fprintf(out, "%sfield %u",
                                    i == 0 ? "" : " ", field);
                        }
                    }
                    fputc(']', out);
                }
                break;
            }
            case FREYA_OPCODE_BUILD_COLLECTION:
                fprintf(out, " %s count=%u",
                        chunk->code[offset] ? "map" : "SET",
                        peek_u16(chunk, offset + 1));
                break;
            case FREYA_OPCODE_BUILD_STRING: {
                uint16_t count = peek_u16(chunk, offset);
                size_t i;
                fprintf(out, " parts=%u literals=[", count);
                for (i = 0; i <= (size_t)count; i++) {
                    fprintf(out, "%s%u", i == 0 ? "" : " ",
                            peek_u16(chunk, offset + 2 + i * 2));
                }
                fputs("] specs=[", out);
                for (i = 0; i < (size_t)count; i++) {
                    size_t at = offset + 2 +
                                ((size_t)count + 1) * 2 + i * 4;
                    fprintf(out, "%s%u.%u", i == 0 ? "" : " ",
                            peek_u16(chunk, at),
                            peek_u16(chunk, at + 2));
                }
                fputc(']', out);
                break;
            }
            case FREYA_OPCODE_FORMAT_VALUE:
                fprintf(out, " width=%u precision=%u",
                        peek_u16(chunk, offset),
                        peek_u16(chunk, offset + 2));
                break;
            case FREYA_OPCODE_SLICE_ARRAY:
            case FREYA_OPCODE_SLICE_STRING:
            case FREYA_OPCODE_BUILD_RANGE:
                fprintf(out, " %u", chunk->code[offset]);
                break;
            case FREYA_OPCODE_BUILD_ENUM: {
                uint16_t index = peek_u16(chunk, offset);
                uint16_t variant = peek_u16(chunk, offset + 2);
                fprintf(out, " %s variant=%u",
                        program->enums[index]->name, variant);
                break;
            }
            case FREYA_OPCODE_CALL_METHOD: {
                uint16_t index = peek_u16(chunk, offset);
                uint16_t argc = peek_u16(chunk, offset + 2);
                uint16_t slot = peek_u16(chunk, offset + 4);
                fprintf(out, " %s/%u writeback=%u",
                        program->functions[index].name, argc, slot);
                break;
            }
            case FREYA_OPCODE_BUILD_TUPLE_FUSED:
            case FREYA_OPCODE_BUILD_ARRAY_FUSED: {
                uint16_t count = peek_u16(chunk, offset);
                uint16_t fused = peek_u16(chunk, offset + 2);
                size_t i;
                fprintf(out, " count=%u fused=[", count);
                for (i = 0; i < fused; i++) {
                    size_t at = offset + 4 + i * 6;
                    fprintf(out, "%s%u:%s/%u", i == 0 ? "" : " ",
                            peek_u16(chunk, at),
                            program->enums[peek_u16(chunk, at + 2)]
                                ->name,
                            peek_u16(chunk, at + 4));
                }
                fputc(']', out);
                break;
            }
            case FREYA_OPCODE_BUILD_ENUM_FUSED: {
                uint16_t index = peek_u16(chunk, offset);
                uint16_t variant = peek_u16(chunk, offset + 2);
                uint16_t struct_index =
                    peek_u16(chunk, offset + 4);
                uint16_t count = peek_u16(chunk, offset + 6);
                size_t fields = struct_index == 0xFFFFu
                                    ? 0
                                    : (size_t)count * 2;
                uint16_t fused =
                    peek_u16(chunk, offset + 8 + fields);
                size_t i;
                fprintf(out, " %s variant=%u payload=%s count=%u",
                        program->enums[index]->name, variant,
                        struct_index == 0xFFFFu
                            ? "tuple"
                            : program->structs[struct_index]->name,
                        count);
                if (struct_index != 0xFFFFu) {
                    fprintf(out, " fields=[");
                    for (i = 0; i < count; i++) {
                        fprintf(out, "%s%u", i == 0 ? "" : " ",
                                peek_u16(chunk,
                                         offset + 8 + i * 2));
                    }
                    fputc(']', out);
                }
                fprintf(out, " fused=[");
                for (i = 0; i < fused; i++) {
                    size_t at = offset + 10 + fields + i * 6;
                    fprintf(out, "%s%u:%s/%u", i == 0 ? "" : " ",
                            peek_u16(chunk, at),
                            program->enums[peek_u16(chunk, at + 2)]
                                ->name,
                            peek_u16(chunk, at + 4));
                }
                fputc(']', out);
                break;
            }
            case FREYA_OPCODE_BUILD_STRUCT:
            case FREYA_OPCODE_BUILD_STRUCT_FUSED: {
                uint16_t index = peek_u16(chunk, offset);
                uint16_t count = peek_u16(chunk, offset + 2);
                size_t i;
                fprintf(out, " %s fields=[", program->structs[index]->name);
                for (i = 0; i < count; i++) {
                    fprintf(out, "%s%u", i == 0 ? "" : " ",
                            peek_u16(chunk, offset + 4 + i * 2));
                }
                fputc(']', out);
                if (opcode == FREYA_OPCODE_BUILD_STRUCT_FUSED) {
                    uint16_t fused =
                        peek_u16(chunk, offset + 4 + count * 2);
                    fprintf(out, " fused=[");
                    for (i = 0; i < fused; i++) {
                        size_t at = offset + 6 + count * 2 + i * 6;
                        fprintf(out, "%s%u:%s/%u",
                                i == 0 ? "" : " ",
                                peek_u16(chunk, at),
                                program->enums[peek_u16(chunk, at + 2)]
                                    ->name,
                                peek_u16(chunk, at + 4));
                    }
                    fputc(']', out);
                }
                break;
            }
            case FREYA_OPCODE_STORE_PATH:
            case FREYA_OPCODE_LOAD_REFERENCE_PATH:
            case FREYA_OPCODE_STORE_PATH_RAW:
            case FREYA_OPCODE_LOAD_PATH:
            case FREYA_OPCODE_TAKE_PATH:
            case FREYA_OPCODE_ENUM_TAG_PATH: {
                uint16_t root = peek_u16(chunk, offset);
                uint16_t count = peek_u16(chunk, offset + 2);
                size_t i;
                fprintf(out, " local=%u steps=[", root);
                for (i = 0; i < count; i++) {
                    uint8_t is_index = chunk->code[offset + 4 + i * 3];
                    uint16_t field =
                        peek_u16(chunk, offset + 4 + i * 3 + 1);
                    if (is_index == 1) {
                        fprintf(out, "%sindex", i == 0 ? "" : " ");
                    } else if (is_index == 3) {
                        fprintf(out, "%smap", i == 0 ? "" : " ");
                    } else if (is_index == 2) {
                        fprintf(out, "%spayload", i == 0 ? "" : " ");
                    } else {
                        fprintf(out, "%sfield %u", i == 0 ? "" : " ", field);
                    }
                }
                fputc(']', out);
                break;
            }
            case FREYA_OPCODE_MAKE_DYNAMIC: {
                uint16_t count = peek_u16(chunk, offset + 1);
                size_t i;
                fprintf(out, " mode=%u vtable=[", chunk->code[offset]);
                for (i = 0; i < count; i++) {
                    fprintf(out, "%s%u", i == 0 ? "" : " ",
                            peek_u16(chunk, offset + 3 + i * 2));
                }
                fputc(']', out);
                break;
            }
            case FREYA_OPCODE_CALL_DYNAMIC:
                fprintf(out, " slot=%u argc=%u mutable_self=%u",
                        peek_u16(chunk, offset),
                        peek_u16(chunk, offset + 2),
                        chunk->code[offset + 4]);
                break;
            default:
                break;
            }
            fprintf(out, " ; line %zu\n", chunk->spans[start].line);
            offset = start + (length == 0 ? 1 : length);
        }
    }
}
