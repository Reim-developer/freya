#ifndef FREYA_BYTECODE_H
#define FREYA_BYTECODE_H

#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "parser/ast.h"
#include "runtime/value.h"

/* Bytecode instruction set. Operand kinds: none, u16, i32 jump offset
   relative to the next instruction, builtin id byte, and the two
   variable-length forms documented in docs/bytecode.md. The X-macro
   list is the single definition shared by compiler, VM, and
   disassembler. */
#define FREYA_OPCODES(X)                                                      \
    X(CONST, U16)                                                             \
    X(VOID, NONE)                                                             \
    X(TRUE, NONE)                                                             \
    X(FALSE, NONE)                                                            \
    X(LOAD_LOCAL, U16)                                                        \
    X(STORE_LOCAL, U16)                                                       \
    X(RELEASE_LOCAL, U16)                                                     \
    X(INC_LOCAL, U16)                                                         \
    X(POP, NONE)                                                              \
    X(DUP, NONE)                                                              \
    X(ADD_INT, NONE)                                                          \
    X(ADD_FLOAT, NONE)                                                        \
    X(CONCAT, NONE)                                                           \
    X(SUB_INT, NONE)                                                          \
    X(SUB_FLOAT, NONE)                                                         \
    X(MUL_INT, NONE)                                                          \
    X(MUL_FLOAT, NONE)                                                        \
    X(DIV_INT, NONE)                                                          \
    X(DIV_FLOAT, NONE)                                                        \
    X(MOD_INT, NONE)                                                          \
    X(NEG_INT, NONE)                                                          \
    X(NEG_FLOAT, NONE)                                                        \
    X(NOT, NONE)                                                              \
    X(EQ_INT, NONE)                                                           \
    X(EQ_FLOAT, NONE)                                                         \
    X(EQ_BOOL, NONE)                                                          \
    X(EQ_STRING, NONE)                                                        \
    X(NE_INT, NONE)                                                          \
    X(NE_FLOAT, NONE)                                                         \
    X(NE_BOOL, NONE)                                                          \
    X(NE_STRING, NONE)                                                        \
    X(LT_INT, NONE)                                                          \
    X(LE_INT, NONE)                                                          \
    X(GT_INT, NONE)                                                          \
    X(GE_INT, NONE)                                                          \
    X(LT_FLOAT, NONE)                                                         \
    X(LE_FLOAT, NONE)                                                         \
    X(GT_FLOAT, NONE)                                                         \
    X(GE_FLOAT, NONE)                                                         \
    X(LT_STRING, NONE)                                                        \
    X(LE_STRING, NONE)                                                        \
    X(GT_STRING, NONE)                                                        \
    X(GE_STRING, NONE)                                                        \
    X(JUMP, I32)                                                              \
    X(JUMP_IF_FALSE, I32)                                                     \
    X(JUMP_IF_FALSE_KEEP, I32)                                                \
    X(JUMP_IF_TRUE_KEEP, I32)                                                 \
    X(CALL, CALL)                                                             \
    X(CALL_BUILTIN, U8)                                                       \
    X(RETURN, NONE)                                                           \
    X(BUILD_ARRAY, U16)                                                       \
    X(BUILD_STRUCT, STRUCT)                                                   \
    X(INDEX_LOAD, NONE)                                                       \
    X(FIELD_LOAD, U16)                                                        \
    X(STORE_PATH, PATH)                                                       \
    X(BIT_AND_INT, NONE)                                                      \
    X(BIT_OR_INT, NONE)                                                       \
    X(BIT_XOR_INT, NONE)                                                      \
    X(BIT_NOT_INT, NONE)                                                      \
    X(SHL_INT, NONE)                                                          \
    X(SHR_INT, NONE)                                                          \
    X(POW_INT, NONE)                                                          \
    X(POW_FLOAT, NONE)                                                        \
    X(FLOOR_DIV_INT, NONE)                                                    \
    X(FLOOR_DIV_FLOAT, NONE)                                                  \
    X(REPEAT_STRING, NONE)                                                    \
    X(CONTAINS_INT, NONE)                                                     \
    X(CONTAINS_FLOAT, NONE)                                                   \
    X(CONTAINS_BOOL, NONE)                                                    \
    X(CONTAINS_STRING, NONE)                                                  \
    X(CONTAINS_ENUM, NONE)                                                    \
    X(CONTAINS_RANGE, NONE)                                                   \
    X(SUBSTRING, NONE)                                                        \
    X(IN_RANGE, NONE)                                                         \
    X(SLICE_ARRAY, U8)                                                        \
    X(SLICE_STRING, U8)                                                       \
    X(BUILD_RANGE, U8)                                                        \
    X(BUILD_ENUM, ENUM)                                                       \
    X(ENUM_TAG, NONE)                                                         \
    X(ENUM_PAYLOAD, NONE)                                                     \
    X(EQ_ENUM, NONE)                                                          \
    X(NE_ENUM, NONE)                                                          \
    X(EQ_RANGE, NONE)                                                         \
    X(NE_RANGE, NONE)                                                         \
    X(CALL_METHOD, METHOD)                                                    \
    X(RANGE_START, NONE)                                                      \
    X(RANGE_END, NONE)                                                        \
    X(RANGE_INCLUSIVE, NONE)

typedef enum {
#define FREYA_OPCODE_ENUM(name, operand) FREYA_OPCODE_##name,
    FREYA_OPCODES(FREYA_OPCODE_ENUM)
#undef FREYA_OPCODE_ENUM
    FREYA_OPCODE_COUNT
} FreyaOpcode;

typedef enum {
    FREYA_BUILTIN_PRINT,
    FREYA_BUILTIN_LEN,
    FREYA_BUILTIN_INT,
    FREYA_BUILTIN_FLOAT
} FreyaBuiltin;

typedef struct {
    uint8_t *code;
    FreyaSpan *spans; /* one span per code byte */
    size_t count;
    size_t capacity;
    FreyaValue *constants; /* owned by the chunk */
    size_t constant_count;
    size_t constant_capacity;
} FreyaChunk;

typedef struct {
    const char *name;
    const char *file; /* defining module path, for diagnostics */
    size_t arity;
    FreyaTypeKind *param_kinds; /* arity entries, owned */
    FreyaTypeKind return_kind;
    size_t max_locals;
    FreyaChunk chunk;
} FreyaCompiledFunction;

typedef struct {
    FreyaCompiledFunction *functions;
    size_t function_count;
    const FreyaStructDecl **structs; /* borrowed from the AST */
    size_t struct_count;
    const FreyaEnumDecl **enums; /* borrowed from the AST */
    size_t enum_count;
    int main_index; /* -1 when absent */
} FreyaCompiledProgram;

const char *freya_opcode_name(FreyaOpcode opcode);
void freya_compiled_program_free(FreyaCompiledProgram *program);

#endif
