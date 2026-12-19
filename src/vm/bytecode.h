#ifndef FREYA_BYTECODE_H
#define FREYA_BYTECODE_H

#include <stddef.h>
#include <stdint.h>

#include "core/core.h"
#include "parser/ast.h"
#include "runtime/value.h"

/* Bytecode instruction set. Operand kinds: none, u16, i32 jump offset
   relative to the next instruction, builtin id byte, and the two
   variable-length forms documented in docs/advanced/bytecode.md. The X-macro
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
    X(RANGE_INCLUSIVE, NONE)                                                  \
    X(MAKE_CELL, NONE)                                                        \
    X(LOAD_RAW_LOCAL, U16)                                                    \
    X(MAKE_CLOSURE, CLOSURE)                                                  \
    X(CALL_VALUE, U16)                                                        \
    X(MAKE_ITERATOR, ITERATOR)                                                \
    X(ITER_NEXT, U16)                                                         \
    X(CALL_CORE_METHOD, CORE_METHOD)                                         \
    X(BUILD_TUPLE, U16)                                                       \
    X(EQ_TUPLE, NONE)                                                         \
    X(NE_TUPLE, NONE)                                                         \
    X(CONTAINS_TUPLE, NONE)                                                   \
    X(TO_STRING_INT, NONE)                                                    \
    X(TO_STRING_FLOAT, NONE)                                                  \
    X(TO_STRING_BOOL, NONE)                                                   \
    X(TO_STRING_CHAR, NONE)                                                   \
    X(FORMAT_VALUE, FORMAT)                                                   \
    X(BUILD_COLLECTION, COLLECTION)                                           \
    X(EQ_COLLECTION, NONE)                                                    \
    X(CONTAINS_COLLECTION, NONE)                                              \
    X(CALL_STD, STD)                                                          \
    X(YIELD, NONE)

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
    FREYA_BUILTIN_FLOAT,
    FREYA_BUILTIN_ASSERT,
    FREYA_BUILTIN_ABS_INT,
    FREYA_BUILTIN_ABS_FLOAT,
    FREYA_BUILTIN_MIN_INT,
    FREYA_BUILTIN_MIN_FLOAT,
    FREYA_BUILTIN_MAX_INT,
    FREYA_BUILTIN_MAX_FLOAT,
    FREYA_BUILTIN_SQRT,
    FREYA_BUILTIN_FLOOR,
    FREYA_BUILTIN_CEIL,
    FREYA_BUILTIN_POW_FLOAT,
    FREYA_BUILTIN_I32,
    FREYA_BUILTIN_U32,
    FREYA_BUILTIN_U64,
    FREYA_BUILTIN_F32,
    FREYA_BUILTIN_CHAR,
    FREYA_BUILTIN_ASSERT_EQ,
    FREYA_BUILTIN_ASSERT_NE,
    FREYA_BUILTIN_ASSERT_TRUE,
    FREYA_BUILTIN_ASSERT_FALSE
} FreyaBuiltin;

typedef enum {
    FREYA_ITER_SOURCE_ARRAY,
    FREYA_ITER_SOURCE_STRING,
    FREYA_ITER_SOURCE_RANGE,
    FREYA_ITER_SOURCE_USER,
    FREYA_ITER_MAP,
    FREYA_ITER_FILTER,
    FREYA_ITER_TAKE,
    FREYA_ITER_SKIP,
    FREYA_ITER_ENUMERATE,
    FREYA_ITER_ZIP,
    FREYA_ITER_GENERATOR
} FreyaIteratorKind;

typedef enum {
    FREYA_CORE_ITER_MAP,
    FREYA_CORE_ITER_FILTER,
    FREYA_CORE_ITER_TAKE,
    FREYA_CORE_ITER_SKIP,
    FREYA_CORE_ITER_ENUMERATE,
    FREYA_CORE_ITER_ZIP,
    FREYA_CORE_ITER_COLLECT,
    FREYA_CORE_ITER_COUNT,
    FREYA_CORE_ITER_SUM_INT,
    FREYA_CORE_ITER_SUM_FLOAT,
    FREYA_CORE_ITER_ANY,
    FREYA_CORE_ITER_ALL,
    FREYA_CORE_ITER_FIND,
    FREYA_CORE_ITER_FOR_EACH,
    FREYA_CORE_ITER_FOLD,
    FREYA_CORE_OPTION_IS_SOME,
    FREYA_CORE_OPTION_IS_NONE,
    FREYA_CORE_OPTION_UNWRAP_OR,
    FREYA_CORE_OPTION_EXPECT,
    FREYA_CORE_OPTION_MAP,
    FREYA_CORE_OPTION_AND_THEN,
    FREYA_CORE_RESULT_IS_OK,
    FREYA_CORE_RESULT_IS_ERR,
    FREYA_CORE_RESULT_UNWRAP_OR,
    FREYA_CORE_RESULT_EXPECT,
    FREYA_CORE_RESULT_MAP,
    FREYA_CORE_RESULT_AND_THEN,
    FREYA_CORE_ARRAY_PUSH,
    FREYA_CORE_ARRAY_POP,
    FREYA_CORE_ARRAY_INSERT,
    FREYA_CORE_ARRAY_REMOVE,
    FREYA_CORE_ARRAY_CONTAINS,
    FREYA_CORE_ARRAY_SORT,
    FREYA_CORE_ARRAY_REVERSE,
    FREYA_CORE_ARRAY_JOIN,
    FREYA_CORE_STRING_SPLIT,
    FREYA_CORE_STRING_TRIM,
    FREYA_CORE_STRING_STARTS_WITH,
    FREYA_CORE_STRING_ENDS_WITH,
    FREYA_CORE_STRING_CONTAINS,
    FREYA_CORE_STRING_REPLACE,
    FREYA_CORE_STRING_UPPER,
    FREYA_CORE_STRING_LOWER,
    FREYA_CORE_STRING_PARSE_INT,
    FREYA_CORE_STRING_PARSE_FLOAT,
    FREYA_CORE_STRING_PARSE_I32,
    FREYA_CORE_STRING_PARSE_U32,
    FREYA_CORE_STRING_PARSE_U64,
    FREYA_CORE_STRING_PARSE_F32,
    FREYA_CORE_WRAPPING_ADD,
    FREYA_CORE_WRAPPING_SUB,
    FREYA_CORE_WRAPPING_MUL,
    FREYA_CORE_STRING_BYTE_LEN,
    FREYA_CORE_STRING_BYTES,
    FREYA_CORE_STRING_BYTE_AT,
    FREYA_CORE_STRING_CHARS,
    FREYA_CORE_MAP_GET,
    FREYA_CORE_MAP_INSERT,
    FREYA_CORE_MAP_REMOVE,
    FREYA_CORE_MAP_CONTAINS,
    FREYA_CORE_MAP_KEYS,
    FREYA_CORE_MAP_VALUES,
    FREYA_CORE_MAP_ENTRIES,
    FREYA_CORE_SET_ADD,
    FREYA_CORE_SET_REMOVE,
    FREYA_CORE_SET_CONTAINS,
    FREYA_CORE_SET_ELEMENTS,
    FREYA_CORE_COLLECTION_IS_EMPTY,
    FREYA_CORE_COLLECTION_CLEAR
} FreyaCoreMethod;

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
    size_t capture_count;
    FreyaTypeKind *param_kinds; /* arity entries, owned */
    FreyaTypeKind return_kind;
    int is_generator; /* calling creates a generator, body deferred */
    size_t max_locals;
    FreyaChunk chunk;
} FreyaCompiledFunction;

/* One native test: a test block compiled to a void function, with
   the setup/teardown function indices of its file (-1 when the
   file declares none). Declaration order within the entry file. */
typedef struct {
    const char *name; /* display name from test "...": */
    const char *file; /* defining module path, or NULL */
    size_t function_index;
    int setup_index;
    int teardown_index;
    int skip;
} FreyaCompiledTest;

typedef struct {
    FreyaCompiledFunction *functions;
    size_t function_count;
    FreyaCompiledTest *tests; /* owned, test_count entries */
    size_t test_count;
    const FreyaStructDecl **structs; /* borrowed from the AST */
    size_t struct_count;
    const FreyaEnumDecl **enums; /* borrowed from the AST */
    size_t enum_count;
    int main_index; /* -1 when absent */
} FreyaCompiledProgram;

const char *freya_opcode_name(FreyaOpcode opcode);

/* Shared instruction decoding: the one definition of operand layout
   used by the disassembler, JIT eligibility, and JIT codegen.
   Returns the total instruction length in bytes at offset, or 0 when
   the opcode is invalid or its operands run past the chunk end. */
size_t freya_bytecode_instruction_length(const FreyaChunk *chunk,
                                         size_t offset);
uint16_t freya_bytecode_read_u16(const FreyaChunk *chunk, size_t offset);
int32_t freya_bytecode_read_i32(const FreyaChunk *chunk, size_t offset);
void freya_compiled_program_free(FreyaCompiledProgram *program);

#endif
