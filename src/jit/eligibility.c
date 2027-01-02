#include "freya/jit.h"

#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Eligibility and validation for both JIT paths. The scalar path
   accepts only the scalar subset (see jit.h), never a generator or a
   reference signature or opcode: its slots copy scalar values and
   would lose the alias. The general path accepts reference opcodes and
   signatures through the shared VM handlers and every other opcode it
   emits, including YIELD (a generator compiles as a native state
   machine resuming by saved bytecode offset). Validation is a dataflow
   over instruction boundaries: one operand-stack depth per reachable
   instruction, jump targets are boundaries with consistent depth,
   operands are in range, and no path falls off the chunk end. Invalid
   bytecode stays on the VM, where it faults as a runtime error. */

static int scalar_kind(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_INTEGER || kind == FREYA_TYPE_FLOAT ||
           kind == FREYA_TYPE_BOOLEAN || kind == FREYA_TYPE_VOID;
}

int freya_jit_scalar_signature(const FreyaCompiledFunction *function) {
    size_t i;
    /* A reference parameter or return looks like its pointee
       kind here; the scalar path would copy the value and lose
       the alias, so it never takes a reference signature. */
    if (function->has_reference_signature) {
        return 0;
    }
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

uint16_t freya_jit_read_u16(const FreyaChunk *chunk, size_t offset) {
    return freya_bytecode_read_u16(chunk, offset);
}

int32_t freya_jit_read_i32(const FreyaChunk *chunk, size_t offset) {
    return freya_bytecode_read_i32(chunk, offset);
}

#if FREYA_JIT_SUPPORTED

static int valid_kind(FreyaTypeKind kind, int allow_void) {
    return kind <= FREYA_TYPE_PTR && (allow_void || kind != FREYA_TYPE_VOID);
}

static int builtin_argc_ok(uint8_t builtin, uint8_t argc) {
    switch ((FreyaBuiltin)builtin) {
    case FREYA_BUILTIN_ASSERT:
    case FREYA_BUILTIN_ASSERT_TRUE:
    case FREYA_BUILTIN_ASSERT_FALSE:
    case FREYA_BUILTIN_PANIC:
        return argc == 1 || argc == 2;
    case FREYA_BUILTIN_ASSERT_EQ:
    case FREYA_BUILTIN_ASSERT_NE:
        return argc == 2 || argc == 3;
    case FREYA_BUILTIN_MIN_INTEGER:
    case FREYA_BUILTIN_MIN_FLOAT:
    case FREYA_BUILTIN_MAX_INTEGER:
    case FREYA_BUILTIN_MAX_FLOAT:
    case FREYA_BUILTIN_POW_FLOAT:
        return argc == 2;
    case FREYA_BUILTIN_PRINT:
    case FREYA_BUILTIN_LEN:
    case FREYA_BUILTIN_INTEGER:
    case FREYA_BUILTIN_FLOAT:
    case FREYA_BUILTIN_ABS_INTEGER:
    case FREYA_BUILTIN_ABS_FLOAT:
    case FREYA_BUILTIN_SQRT:
    case FREYA_BUILTIN_FLOOR:
    case FREYA_BUILTIN_CEIL:
    case FREYA_BUILTIN_I32:
    case FREYA_BUILTIN_U32:
    case FREYA_BUILTIN_U64:
    case FREYA_BUILTIN_F32:
    case FREYA_BUILTIN_CHARACTER:
        return argc == 1;
    }
    return 0;
}

static int std_argc_ok(uint8_t id, uint8_t argc) {
    switch ((FreyaStdFn)id) {
    case FREYA_STD_READ_LINE:
    case FREYA_STD_ARGS:
    case FREYA_STD_TIME_NOW:
    case FREYA_STD_REFLECT_TYPE_NAMES:
    case FREYA_STD_ASYNC_YIELD:
    case FREYA_STD_ASYNC_TASK_GROUP_NEW:
    case FREYA_STD_FFI_NULL:
    case FREYA_STD_ENV_OS:
    case FREYA_STD_ENV_ARCH:
        return argc == 0;
    case FREYA_STD_REFLECT_CALL_DYNAMIC:
    case FREYA_STD_TLS_LISTEN:
    case FREYA_STD_PROCESS_WRITE_STDIN:
    case FREYA_STD_ASYNC_PROCESS_WRITE_STDIN:
        return argc == 3;
    case FREYA_STD_PROCESS_READ_PIPE:
    case FREYA_STD_ASYNC_PROCESS_READ_PIPE:
        return argc == 4;
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_ASYNC_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL:
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL:
        return argc == 11;
    case FREYA_STD_PROCESS_COMMAND:
    case FREYA_STD_ASYNC_PROCESS_COMMAND:
        return argc == 9;
    case FREYA_STD_PROCESS_SPAWN:
    case FREYA_STD_PROCESS_SPAWN_PIPED:
    case FREYA_STD_ASYNC_PROCESS_SPAWN:
    case FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED:
        return argc == 7;
    case FREYA_STD_REFLECT_GET_FIELD:
    case FREYA_STD_PROCESS_WAIT:
    case FREYA_STD_ASYNC_PROCESS_WAIT:
    case FREYA_STD_FS_WRITE_BYTES:
    case FREYA_STD_FS_RENAME:
    case FREYA_STD_FS_SET_MODIFIED_MS:
        return argc == 2;
    case FREYA_STD_WRITE_FILE:
    case FREYA_STD_WRITE_TEXT_FILE:
    case FREYA_STD_ASYNC_TASK_GROUP_SPAWN:
    case FREYA_STD_ASYNC_SEND:
    case FREYA_STD_ASYNC_WRITE_FILE:
    case FREYA_STD_RANDOM_INTEGER:
    case FREYA_STD_FFI_PTR_ADD:
    case FREYA_STD_FFI_WRITE_INTEGER:
    case FREYA_STD_FFI_WRITE_FLOAT:
    case FREYA_STD_FFI_WRITE_BYTE:
    case FREYA_STD_ENV_SET:
    case FREYA_STD_CRYPTO_HMAC_SHA256:
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_READ_BYTES:
    case FREYA_STD_TCP_WRITE_BYTES:
    case FREYA_STD_ASYNC_TCP_CONNECT:
    case FREYA_STD_ASYNC_TCP_READ:
    case FREYA_STD_ASYNC_TCP_WRITE:
    case FREYA_STD_ASYNC_TCP_READ_BYTES:
    case FREYA_STD_ASYNC_TCP_WRITE_BYTES:
    case FREYA_STD_TLS_READ:
    case FREYA_STD_TLS_WRITE:
    case FREYA_STD_TLS_READ_BYTES:
    case FREYA_STD_TLS_WRITE_BYTES:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_ASYNC_HTTPS_GET_CA:
    case FREYA_STD_STRING_COUNT:
    case FREYA_STD_FS_GLOB_MATCH:
        return argc == 2;
    case FREYA_STD_READ_FILE:
    case FREYA_STD_READ_TEXT_FILE:
    case FREYA_STD_ENV:
    case FREYA_STD_SLEEP_MS:
    case FREYA_STD_RANDOM_SEED:
    case FREYA_STD_EXIT:
    case FREYA_STD_STRING_FROM_BYTES:
    case FREYA_STD_JSON_PARSE:
    case FREYA_STD_JSON_STRINGIFY:
    case FREYA_STD_REFLECT_TYPE_INFO:
    case FREYA_STD_REFLECT_TYPE_NAME:
    case FREYA_STD_REFLECT_TO_JSON:
    case FREYA_STD_REFLECT_FROM_JSON:
    case FREYA_STD_ASYNC_SLEEP:
    case FREYA_STD_ASYNC_SPAWN_TASK:
    case FREYA_STD_ASYNC_BLOCK_ON_TASK:
    case FREYA_STD_ASYNC_DETACH_TASK:
    case FREYA_STD_ASYNC_DETACH_GROUP:
    case FREYA_STD_ASYNC_TASK_GROUP_JOIN:
    case FREYA_STD_CHANNEL:
    case FREYA_STD_CHANNEL_UNBOUNDED:
    case FREYA_STD_SELECT:
    case FREYA_STD_SELECT_ASYNC:
    case FREYA_STD_THREAD_SPAWN:
    case FREYA_STD_ASYNC_RECV:
    case FREYA_STD_ASYNC_READ_FILE:
    case FREYA_STD_FFI_ALLOC:
    case FREYA_STD_FFI_FREE:
    case FREYA_STD_FFI_READ_INTEGER:
    case FREYA_STD_FFI_READ_FLOAT:
    case FREYA_STD_FFI_READ_BYTE:
    case FREYA_STD_FFI_IS_NULL:
    case FREYA_STD_FFI_CALLBACK:
    case FREYA_STD_FS_EXISTS:
    case FREYA_STD_FS_REMOVE:
    case FREYA_STD_FS_MKDIR:
    case FREYA_STD_FS_READ_DIR:
    case FREYA_STD_PROCESS_RUN:
    case FREYA_STD_CRYPTO_SHA256:
    case FREYA_STD_CRYPTO_SHA256_FILE:
    case FREYA_STD_RANDOM_BYTES:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_ASYNC_TCP_ACCEPT:
    case FREYA_STD_TCP_CLOSE:
    case FREYA_STD_TLS_ACCEPT:
    case FREYA_STD_TLS_CLOSE:
    case FREYA_STD_TCP_LOCAL_PORT:
    case FREYA_STD_TLS_LOCAL_PORT:
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_STRING_REVERSE:
    case FREYA_STD_PROCESS_KILL:
    case FREYA_STD_PROCESS_CLOSE_STDIN:
    case FREYA_STD_PROCESS_ID:
    case FREYA_STD_FS_READ_BYTES:
    case FREYA_STD_FS_REMOVE_ALL:
    case FREYA_STD_FS_IS_DIR:
    case FREYA_STD_FS_MKDIR_ALL:
    case FREYA_STD_FS_MODIFIED_MS:
        return argc == 1;
    case FREYA_STD_NONE:
        return 0;
    }
    return 0;
}

static int core_method_aux_ok(const FreyaCompiledProgram *program,
                              uint16_t method, uint16_t aux) {
    switch ((FreyaCoreMethod)method) {
    case FREYA_CORE_ITER_ENUMERATE:
    case FREYA_CORE_ITER_ZIP:
        return aux < program->struct_count;
    case FREYA_CORE_ITER_FIND:
    case FREYA_CORE_OPTION_MAP:
    case FREYA_CORE_RESULT_MAP:
    case FREYA_CORE_ARRAY_POP:
    case FREYA_CORE_ARRAY_REMOVE:
    case FREYA_CORE_STRING_PARSE_INTEGER:
    case FREYA_CORE_STRING_PARSE_FLOAT:
    case FREYA_CORE_STRING_PARSE_I32:
    case FREYA_CORE_STRING_PARSE_U32:
    case FREYA_CORE_STRING_PARSE_U64:
    case FREYA_CORE_STRING_PARSE_F32:
    case FREYA_CORE_MAP_GET:
    case FREYA_CORE_MAP_INSERT:
    case FREYA_CORE_MAP_REMOVE:
    case FREYA_CORE_CHANNEL_RECV:
    case FREYA_CORE_CHANNEL_TRY_RECV:
    case FREYA_CORE_JOIN_HANDLE_JOIN:
        return aux < program->enum_count;
    case FREYA_CORE_ITER_SUM_INTEGER:
        return aux == FREYA_TYPE_INTEGER || aux == FREYA_TYPE_I32 ||
               aux == FREYA_TYPE_U32 || aux == FREYA_TYPE_U64;
    case FREYA_CORE_ITER_SUM_FLOAT:
        return aux == FREYA_TYPE_FLOAT || aux == FREYA_TYPE_F32;
    case FREYA_CORE_ARRAY_SORT:
        return aux == 0 || aux == FREYA_CORE_AUX_SORT_PLACE;
    default:
        return method <= FREYA_CORE_ARRAY_CLEAR;
    }
}

typedef struct {
    const FreyaCompiledProgram *program;
    const FreyaCompiledFunction *function;
    int scalar_only;
} Analyze;

/* The fused descriptor list of a fused construction,
   at the fused count operand: between one and thirty-one
   descriptors, each naming a stack position below
   count, an enum, and a variant of it, with no
   repeated position. The tuple form of BUILD_ENUM_FUSED
   may carry an empty list, its payload slab alone
   being the fusion; allow_empty admits that form. */
static int fused_descriptors_ok(
    const FreyaCompiledProgram *program,
    const FreyaChunk *chunk, size_t offset, uint16_t count,
    int allow_empty) {
    uint16_t fused = freya_jit_read_u16(chunk, offset);
    size_t i;
    size_t j;
    if (fused > 31 || fused > count ||
        (fused == 0 && !allow_empty)) {
        return 0;
    }
    for (i = 0; i < fused; i++) {
        size_t at = offset + 2 + i * 6;
        uint16_t position = freya_jit_read_u16(chunk, at);
        uint16_t enum_index = freya_jit_read_u16(chunk, at + 2);
        uint16_t variant = freya_jit_read_u16(chunk, at + 4);
        if (position >= count ||
            enum_index >= program->enum_count ||
            variant >=
                program->enums[enum_index]->variants.count) {
            return 0;
        }
        for (j = 0; j < i; j++) {
            if (freya_jit_read_u16(chunk,
                                   offset + 2 + j * 6) ==
                position) {
                return 0; /* duplicate fused position */
            }
        }
    }
    return 1;
}

/* Validates operands and reports the stack effect: values consumed
   (minimum depth required) and the depth delta. Returns 0 when the
   instruction is ineligible. */
static int instruction_effect(const Analyze *analyze, size_t offset,
                              long *need_out, long *delta_out) {
    const FreyaCompiledProgram *program = analyze->program;
    const FreyaCompiledFunction *function = analyze->function;
    const FreyaChunk *chunk = &function->chunk;
    FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
    long need = 0;
    long delta = 0;
    if (analyze->scalar_only) {
        switch (opcode) {
        case FREYA_OPCODE_CONST:
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_TRUE:
        case FREYA_OPCODE_FALSE:
        case FREYA_OPCODE_LOAD_LOCAL:
        case FREYA_OPCODE_STORE_LOCAL:
        case FREYA_OPCODE_RELEASE_LOCAL:
        case FREYA_OPCODE_INC_LOCAL:
        case FREYA_OPCODE_POP:
        case FREYA_OPCODE_DUP:
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_MUL_INTEGER:
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_MOD_INTEGER:
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_NEG_INTEGER:
        case FREYA_OPCODE_NEG_FLOAT:
        case FREYA_OPCODE_NOT:
        case FREYA_OPCODE_EQ_INTEGER:
        case FREYA_OPCODE_NE_INTEGER:
        case FREYA_OPCODE_LT_INTEGER:
        case FREYA_OPCODE_LE_INTEGER:
        case FREYA_OPCODE_GT_INTEGER:
        case FREYA_OPCODE_GE_INTEGER:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT:
        case FREYA_OPCODE_EQ_BOOLEAN:
        case FREYA_OPCODE_NE_BOOLEAN:
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
        case FREYA_OPCODE_BIT_NOT_INTEGER:
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
        case FREYA_OPCODE_JUMP:
        case FREYA_OPCODE_JUMP_IF_FALSE:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
        case FREYA_OPCODE_CALL:
        case FREYA_OPCODE_CALL_BUILTIN:
        case FREYA_OPCODE_RETURN:
            break;
        default:
            return 0;
        }
    }
    switch (opcode) {
    case FREYA_OPCODE_CONST: {
        uint16_t index = freya_jit_read_u16(chunk, offset + 1);
        FreyaTypeKind kind;
        if (index >= chunk->constant_count) {
            return 0;
        }
        kind = chunk->constants[index].kind;
        if (analyze->scalar_only &&
            kind != FREYA_TYPE_INTEGER && kind != FREYA_TYPE_FLOAT &&
            kind != FREYA_TYPE_BOOLEAN) {
            return 0;
        }
        if (!valid_kind(kind, 1)) {
            return 0;
        }
        delta = 1;
        break;
    }
    case FREYA_OPCODE_VOID:
    case FREYA_OPCODE_TRUE:
    case FREYA_OPCODE_FALSE:
        delta = 1;
        break;
    case FREYA_OPCODE_LOAD_LOCAL:
    case FREYA_OPCODE_LOAD_RAW_LOCAL:
    case FREYA_OPCODE_TAKE_LOCAL:
        if (freya_jit_read_u16(chunk, offset + 1) >=
            function->max_locals) {
            return 0;
        }
        delta = 1;
        break;
    case FREYA_OPCODE_STORE_LOCAL:
    case FREYA_OPCODE_STORE_RAW_LOCAL:
        if (freya_jit_read_u16(chunk, offset + 1) >=
            function->max_locals) {
            return 0;
        }
        need = 1;
        delta = -1;
        break;
    case FREYA_OPCODE_RELEASE_LOCAL:
    case FREYA_OPCODE_INC_LOCAL:
        if (freya_jit_read_u16(chunk, offset + 1) >=
            function->max_locals) {
            return 0;
        }
        break;
    case FREYA_OPCODE_POP:
    case FREYA_OPCODE_JUMP_IF_FALSE:
        need = 1;
        delta = -1;
        break;
    case FREYA_OPCODE_DUP:
    case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
    case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
        need = 1;
        delta = opcode == FREYA_OPCODE_DUP ? 1 : 0;
        break;
    case FREYA_OPCODE_ADD_INTEGER:
    case FREYA_OPCODE_SUB_INTEGER:
    case FREYA_OPCODE_MUL_INTEGER:
    case FREYA_OPCODE_DIV_INTEGER:
    case FREYA_OPCODE_MOD_INTEGER:
    case FREYA_OPCODE_ADD_FLOAT:
    case FREYA_OPCODE_SUB_FLOAT:
    case FREYA_OPCODE_MUL_FLOAT:
    case FREYA_OPCODE_DIV_FLOAT:
    case FREYA_OPCODE_CONCAT:
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_LT_INTEGER:
    case FREYA_OPCODE_LE_INTEGER:
    case FREYA_OPCODE_GT_INTEGER:
    case FREYA_OPCODE_GE_INTEGER:
    case FREYA_OPCODE_EQ_FLOAT:
    case FREYA_OPCODE_NE_FLOAT:
    case FREYA_OPCODE_LT_FLOAT:
    case FREYA_OPCODE_LE_FLOAT:
    case FREYA_OPCODE_GT_FLOAT:
    case FREYA_OPCODE_GE_FLOAT:
    case FREYA_OPCODE_EQ_BOOLEAN:
    case FREYA_OPCODE_NE_BOOLEAN:
    case FREYA_OPCODE_EQ_STRING:
    case FREYA_OPCODE_NE_STRING:
    case FREYA_OPCODE_LT_STRING:
    case FREYA_OPCODE_LE_STRING:
    case FREYA_OPCODE_GT_STRING:
    case FREYA_OPCODE_GE_STRING:
    case FREYA_OPCODE_BIT_AND_INTEGER:
    case FREYA_OPCODE_BIT_OR_INTEGER:
    case FREYA_OPCODE_BIT_XOR_INTEGER:
    case FREYA_OPCODE_SHL_INTEGER:
    case FREYA_OPCODE_SHR_INTEGER:
    case FREYA_OPCODE_POW_INTEGER:
    case FREYA_OPCODE_POW_FLOAT:
    case FREYA_OPCODE_FLOOR_DIV_INTEGER:
    case FREYA_OPCODE_FLOOR_DIV_FLOAT:
    case FREYA_OPCODE_REPEAT_STRING:
    case FREYA_OPCODE_CONTAINS_INTEGER:
    case FREYA_OPCODE_CONTAINS_FLOAT:
    case FREYA_OPCODE_CONTAINS_BOOLEAN:
    case FREYA_OPCODE_CONTAINS_STRING:
    case FREYA_OPCODE_CONTAINS_ENUM:
    case FREYA_OPCODE_CONTAINS_RANGE:
    case FREYA_OPCODE_CONTAINS_TUPLE:
    case FREYA_OPCODE_SUBSTRING:
    case FREYA_OPCODE_IN_RANGE:
    case FREYA_OPCODE_EQ_ENUM:
    case FREYA_OPCODE_NE_ENUM:
    case FREYA_OPCODE_EQ_RANGE:
    case FREYA_OPCODE_NE_RANGE:
    case FREYA_OPCODE_EQ_TUPLE:
    case FREYA_OPCODE_NE_TUPLE:
    case FREYA_OPCODE_EQ_COLLECTION:
    case FREYA_OPCODE_CONTAINS_COLLECTION:
    case FREYA_OPCODE_EQ_IDENTITY:
    case FREYA_OPCODE_NE_IDENTITY:
    case FREYA_OPCODE_INDEX_LOAD:
    case FREYA_OPCODE_MAP_GET_OR_PROBE:
    case FREYA_OPCODE_MAP_GET_OR_SELECT:
    case FREYA_OPCODE_BUILD_RANGE:
        need = 2;
        delta = -1;
        break;
    case FREYA_OPCODE_NEG_INTEGER:
    case FREYA_OPCODE_NEG_FLOAT:
    case FREYA_OPCODE_NOT:
    case FREYA_OPCODE_BIT_NOT_INTEGER:
    case FREYA_OPCODE_ENUM_TAG:
    case FREYA_OPCODE_ENUM_PAYLOAD:
    case FREYA_OPCODE_RANGE_START:
    case FREYA_OPCODE_RANGE_END:
    case FREYA_OPCODE_RANGE_INCLUSIVE:
    case FREYA_OPCODE_MAKE_CELL:
    case FREYA_OPCODE_MAKE_REFERENCE:
    case FREYA_OPCODE_DEREF_REFERENCE:
    case FREYA_OPCODE_TO_STRING_INTEGER:
    case FREYA_OPCODE_TO_STRING_FLOAT:
    case FREYA_OPCODE_TO_STRING_BOOLEAN:
    case FREYA_OPCODE_TO_STRING_CHARACTER:
    case FREYA_OPCODE_FORMAT_VALUE:
    case FREYA_OPCODE_FIELD_LOAD:
    case FREYA_OPCODE_BUILD_ENUM:
        need = 1;
        if (opcode == FREYA_OPCODE_BUILD_ENUM) {
            uint16_t index = freya_jit_read_u16(chunk, offset + 1);
            uint16_t variant = freya_jit_read_u16(chunk, offset + 3);
            if (index >= program->enum_count ||
                variant >= program->enums[index]->variants.count) {
                return 0;
            }
        }
        break;
    case FREYA_OPCODE_JUMP:
        break;
    case FREYA_OPCODE_RETURN:
        need = 1;
        delta = -1;
        break;
    case FREYA_OPCODE_CALL:
    case FREYA_OPCODE_CALL_METHOD: {
        uint16_t callee = freya_jit_read_u16(chunk, offset + 1);
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        if (callee >= program->function_count ||
            argc != program->functions[callee].arity) {
            return 0;
        }
        if (analyze->scalar_only &&
            !freya_jit_scalar_signature(&program->functions[callee])) {
            return 0;
        }
        if (opcode == FREYA_OPCODE_CALL_METHOD) {
            uint16_t writeback = freya_jit_read_u16(chunk, offset + 5);
            if (writeback != 0xFFFFu &&
                writeback >= function->max_locals) {
                return 0;
            }
        }
        need = argc;
        delta = 1 - (long)argc;
        break;
    }
    case FREYA_OPCODE_CALL_BUILTIN:
        if (!builtin_argc_ok(chunk->code[offset + 1],
                             chunk->code[offset + 2]) ||
            (analyze->scalar_only &&
             !freya_jit_scalar_builtin_shape(chunk->code[offset + 1],
                                   chunk->code[offset + 2]))) {
            return 0;
        }
        need = chunk->code[offset + 2];
        delta = 1 - need;
        break;
    case FREYA_OPCODE_BUILD_ARRAY:
    case FREYA_OPCODE_BUILD_TUPLE: {
        uint16_t count = freya_jit_read_u16(chunk, offset + 1);
        need = count;
        delta = 1 - (long)count;
        break;
    }
    case FREYA_OPCODE_BUILD_STRUCT:
    case FREYA_OPCODE_BUILD_STRUCT_FUSED: {
        uint16_t index = freya_jit_read_u16(chunk, offset + 1);
        uint16_t count = freya_jit_read_u16(chunk, offset + 3);
        size_t i;
        size_t j;
        if (index >= program->struct_count ||
            count > program->structs[index]->fields.count) {
            return 0;
        }
        for (i = 0; i < count; i++) {
            uint16_t field =
                freya_jit_read_u16(chunk, offset + 5 + i * 2);
            if (field >= program->structs[index]->fields.count) {
                return 0;
            }
            for (j = 0; j < i; j++) {
                if (freya_jit_read_u16(chunk, offset + 5 + j * 2) ==
                    field) {
                    return 0; /* duplicate field would leak a value */
                }
            }
        }
        if (opcode == FREYA_OPCODE_BUILD_STRUCT_FUSED &&
            !fused_descriptors_ok(
                program, chunk,
                offset + 5 + (size_t)count * 2, count, 0)) {
            return 0;
        }
        need = count;
        delta = 1 - (long)count;
        break;
    }
    case FREYA_OPCODE_BUILD_TUPLE_FUSED:
    case FREYA_OPCODE_BUILD_ARRAY_FUSED: {
        uint16_t count = freya_jit_read_u16(chunk, offset + 1);
        if (!fused_descriptors_ok(program, chunk, offset + 3,
                                  count, 0)) {
            return 0;
        }
        need = count;
        delta = 1 - (long)count;
        break;
    }
    case FREYA_OPCODE_BUILD_ENUM_FUSED: {
        uint16_t index = freya_jit_read_u16(chunk, offset + 1);
        uint16_t variant = freya_jit_read_u16(chunk, offset + 3);
        uint16_t struct_index =
            freya_jit_read_u16(chunk, offset + 5);
        uint16_t count = freya_jit_read_u16(chunk, offset + 7);
        size_t fields = 0;
        size_t i;
        size_t j;
        if (index >= program->enum_count ||
            variant >= program->enums[index]->variants.count) {
            return 0;
        }
        if (struct_index != 0xFFFFu) {
            if (struct_index >= program->struct_count ||
                count >
                    program->structs[struct_index]->fields.count) {
                return 0;
            }
            fields = (size_t)count * 2;
            for (i = 0; i < count; i++) {
                uint16_t field = freya_jit_read_u16(
                    chunk, offset + 9 + i * 2);
                if (field >=
                    program->structs[struct_index]->fields.count) {
                    return 0;
                }
                for (j = 0; j < i; j++) {
                    if (freya_jit_read_u16(
                            chunk, offset + 9 + j * 2) == field) {
                        return 0; /* duplicate field */
                    }
                }
            }
        }
        if (!fused_descriptors_ok(program, chunk,
                                  offset + 9 + fields, count,
                                  1)) {
            return 0;
        }
        need = count;
        delta = 1 - (long)count;
        break;
    }
    case FREYA_OPCODE_STORE_PATH:
    case FREYA_OPCODE_STORE_PATH_RAW:
    case FREYA_OPCODE_LOAD_REFERENCE_PATH:
    case FREYA_OPCODE_LOAD_PATH:
    case FREYA_OPCODE_TAKE_PATH:
    case FREYA_OPCODE_ENUM_TAG_PATH: {
        uint16_t root = freya_jit_read_u16(chunk, offset + 1);
        uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
        size_t i;
        long indexes = 0;
        /* A load may name the root local itself (zero steps);
           a path store always steps into the root. Enum
           payload steps (kind 2) are admitted for the loads,
           the take, and the tag read: a value pattern load
           and a reference
           pattern load walk the payload through the shared
           handler, which materializes a private payload slot
           before the reference promotion writes into it, and
           a pattern binding take moves the payload out of
           the hidden scrutinee, each exactly as the VM does.
           A store through a payload has no surface form and
           stays on the VM. */
        if (root >= function->max_locals ||
            (opcode != FREYA_OPCODE_LOAD_REFERENCE_PATH &&
             opcode != FREYA_OPCODE_LOAD_PATH &&
             opcode != FREYA_OPCODE_TAKE_PATH &&
             opcode != FREYA_OPCODE_ENUM_TAG_PATH && steps == 0)) {
            return 0;
        }
        for (i = 0; i < steps; i++) {
            uint8_t kind = chunk->code[offset + 5 + i * 3];
            /* A map entry step (kind 3) is admitted for the
               place load and store a mutating method
               receiver emits; the inline walks decline it
               and the shared handler finds the entry. */
            if (kind == 3) {
                if (opcode != FREYA_OPCODE_LOAD_PATH &&
                    opcode != FREYA_OPCODE_STORE_PATH) {
                    return 0;
                }
            } else if (kind > (opcode == FREYA_OPCODE_STORE_PATH ||
                                       opcode ==
                                           FREYA_OPCODE_STORE_PATH_RAW
                                   ? 1
                                   : 2)) {
                return 0;
            }
            indexes += kind == 1 || kind == 3;
        }
        if (opcode == FREYA_OPCODE_LOAD_REFERENCE_PATH ||
            opcode == FREYA_OPCODE_LOAD_PATH ||
            opcode == FREYA_OPCODE_TAKE_PATH ||
            opcode == FREYA_OPCODE_ENUM_TAG_PATH) {
            need = indexes;
            delta = 1 - indexes;
        } else {
            need = 1 + indexes;
            delta = -need;
        }
        break;
    }
    case FREYA_OPCODE_SLICE_ARRAY:
    case FREYA_OPCODE_SLICE_STRING:
        need = 3;
        delta = -2;
        break;
    case FREYA_OPCODE_MAKE_CLOSURE: {
        uint16_t index = freya_jit_read_u16(chunk, offset + 1);
        uint16_t captures = freya_jit_read_u16(chunk, offset + 3);
        if (index >= program->function_count ||
            captures != program->functions[index].capture_count) {
            return 0;
        }
        need = captures;
        delta = 1 - (long)captures;
        break;
    }
    case FREYA_OPCODE_CALL_VALUE: {
        uint16_t argc = freya_jit_read_u16(chunk, offset + 1);
        if (argc > 1024) {
            return 0;
        }
        need = (long)argc + 1;
        delta = -(long)argc;
        break;
    }
    case FREYA_OPCODE_MAKE_ITERATOR: {
        uint8_t kind = chunk->code[offset + 1];
        uint16_t aux = freya_jit_read_u16(chunk, offset + 2);
        if (kind > FREYA_ITER_SOURCE_DYNAMIC ||
            (kind == FREYA_ITER_SOURCE_USER &&
             aux >= program->function_count)) {
            return 0;
        }
        need = 1;
        break;
    }
    case FREYA_OPCODE_ITER_NEXT:
        if (freya_jit_read_u16(chunk, offset + 1) >=
            program->enum_count) {
            return 0;
        }
        need = 1;
        break;
    case FREYA_OPCODE_CALL_CORE_METHOD: {
        uint16_t method = freya_jit_read_u16(chunk, offset + 1);
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        uint16_t writeback = freya_jit_read_u16(chunk, offset + 5);
        uint16_t aux = freya_jit_read_u16(chunk, offset + 7);
        if (argc < 1 || argc > 3 ||
            (writeback != 0xFFFFu &&
             writeback >= function->max_locals) ||
            !core_method_aux_ok(program, method, aux)) {
            return 0;
        }
        if (aux & FREYA_CORE_AUX_SORT_PLACE) {
            /* Trailing receiver place operands: root and
               index locals inside the frame, bounded steps. */
            uint16_t root = freya_jit_read_u16(chunk, offset + 9);
            uint16_t steps =
                freya_jit_read_u16(chunk, offset + 11);
            size_t i;
            size_t index_at = offset + 13 + (size_t)steps * 3;
            if (method != FREYA_CORE_ARRAY_SORT || argc != 2 ||
                root >= function->max_locals || steps == 0 ||
                steps > 80) {
                return 0;
            }
            for (i = 0; i < steps; i++) {
                uint8_t kind = chunk->code[offset + 13 + i * 3];
                if (kind > 2) {
                    return 0;
                }
                if (kind == 1) {
                    if (freya_jit_read_u16(chunk, index_at) >=
                        function->max_locals) {
                        return 0;
                    }
                    index_at += 2;
                }
            }
        }
        need = argc;
        delta = 1 - (long)argc;
        break;
    }
    case FREYA_OPCODE_BUILD_STRING: {
        uint16_t count = freya_jit_read_u16(chunk, offset + 1);
        size_t i;
        if (count == 0 || count > 64) {
            return 0;
        }
        for (i = 0; i <= (size_t)count; i++) {
            uint16_t index =
                freya_jit_read_u16(chunk, offset + 3 + i * 2);
            if (index >= chunk->constant_count ||
                chunk->constants[index].kind != FREYA_TYPE_STRING) {
                return 0;
            }
        }
        need = count;
        delta = 1 - (long)count;
        break;
    }
    case FREYA_OPCODE_BUILD_COLLECTION: {
        uint8_t is_map = chunk->code[offset + 1];
        uint16_t count = freya_jit_read_u16(chunk, offset + 2);
        if (is_map > 1) {
            return 0;
        }
        need = (long)count * (is_map ? 2 : 1);
        delta = 1 - need;
        break;
    }
    case FREYA_OPCODE_CALL_STD: {
        uint8_t id = chunk->code[offset + 1];
        uint8_t argc = chunk->code[offset + 2];
        uint16_t enum_index = freya_jit_read_u16(chunk, offset + 3);
        if (!std_argc_ok(id, argc) ||
            (id == FREYA_STD_REFLECT_FROM_JSON
                 ? enum_index >= program->reflect_descriptor_count
                 : (enum_index != 0xFFFFu &&
                    enum_index >= program->enum_count))) {
            return 0;
        }
        need = argc;
        delta = 1 - (long)argc;
        break;
    }
    case FREYA_OPCODE_MAKE_DYNAMIC: {
        uint8_t mode = chunk->code[offset + 1];
        uint16_t count = freya_jit_read_u16(chunk, offset + 2);
        size_t i;
        if (mode > FREYA_DYNAMIC_ITERATOR || count > 1024) {
            return 0;
        }
        if (mode != FREYA_DYNAMIC_UPCAST &&
            mode != FREYA_DYNAMIC_ITERATOR) {
            for (i = 0; i < count; i++) {
                if (freya_jit_read_u16(chunk,
                                       offset + 4 + i * 2) >=
                    program->function_count) {
                    return 0;
                }
            }
        }
        if (mode == FREYA_DYNAMIC_ITERATOR &&
            (count != 1 ||
             freya_jit_read_u16(chunk, offset + 4) >=
                 program->enum_count)) {
            return 0;
        }
        need = mode == FREYA_DYNAMIC_UPCAST ? 2 : 3;
        delta = 1 - need;
        break;
    }
    case FREYA_OPCODE_CALL_DYNAMIC: {
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        if (argc > 1024 || chunk->code[offset + 5] > 1) {
            return 0;
        }
        need = (long)argc + 1;
        delta = -(long)argc;
        break;
    }
    case FREYA_OPCODE_YIELD:
        if (analyze->scalar_only || !function->is_generator) {
            return 0;
        }
        need = 1;
        delta = -1;
        break;
    case FREYA_OPCODE_AWAIT:
        if (analyze->scalar_only || !function->is_async) {
            return 0;
        }
        need = 1;
        delta = 0;
        break;
    case FREYA_OPCODE_DEFER_PUSH: {
        /* A deferred cleanup registers on the shared defer
           stack with its segment watermark rebased into the
           general frame (inline.c), and runs at the matching
           DEFER_RUN or on the frame error unwind. A
           generator or asynchronous body keeps its cleanups
           on the VM: its frame suspends with the records
           packed against the saved stack, and the packed
           form names no segment bound, so the general path
           declines the body rather than guessing one. A
           synchronous body a generator or task calls still
           compiles; its cleanups run before it returns. */
        uint16_t watermark = freya_jit_read_u16(chunk, offset + 1);
        if (analyze->scalar_only || function->is_generator ||
            function->is_async ||
            watermark > function->max_locals) {
            return 0;
        }
        need = 1;
        delta = -1;
        break;
    }
    case FREYA_OPCODE_DEFER_RUN:
        if (analyze->scalar_only || function->is_generator ||
            function->is_async ||
            freya_jit_read_u16(chunk, offset + 1) == 0) {
            return 0;
        }
        break;
    default:
        return 0;
    }
    *need_out = need;
    *delta_out = delta;
    return 1;
}

static int analyze_path(const FreyaCompiledProgram *program,
                        size_t function_index, int scalar_only,
                        size_t *max_stack_out, int32_t *depths_out) {
    const FreyaCompiledFunction *function =
        &program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    Analyze analyze;
    int32_t *depths;
    uint8_t *boundary;
    size_t *worklist;
    size_t work_count = 0;
    size_t max_depth = 0;
    size_t ip;
    int ok = 0;
    if ((scalar_only && (function->is_generator || function->is_async)) ||
        function->is_foreign || function->is_native ||
        function->arity > 1024 ||
        function->capture_count > 1024 ||
        function->arity + function->capture_count >
            function->max_locals ||
        function->max_locals > 4096 || chunk->count == 0 ||
        !valid_kind(function->return_kind, 1)) {
        return 0;
    }
    for (ip = 0; ip < function->arity; ip++) {
        if (!valid_kind(function->param_kinds[ip], 0)) {
            return 0;
        }
    }
    if (scalar_only &&
        (!freya_jit_scalar_signature(function) ||
         function->capture_count != 0)) {
        return 0;
    }
    /* A reference signature and a reference capture compile
       only on the general path: the scalar checks above
       already declined both, and the general frame holds the
       reference cell as an owned value exactly as the VM
       stack does. A captured reference slot holds the cell
       itself, inside a capture cell when the binding is
       mutable and can rebind; loads, stores, and the raw
       rebind store walk those cells exactly as the VM
       handlers do, MAKE_CLOSURE copies the cell pointer
       into the closure environment, and every frame that
       receives a capture owns its retained copy, so the
       place outlives the creating frame and mutation or
       rebinding is visible through every alias. */
    if (scalar_only && function->has_reference_signature) {
        return 0;
    }
    depths = (int32_t *)malloc(chunk->count * sizeof *depths);
    boundary = (uint8_t *)calloc(chunk->count, 1);
    worklist = (size_t *)malloc(chunk->count * sizeof *worklist);
    if (depths == NULL || boundary == NULL || worklist == NULL) {
        free(depths);
        free(boundary);
        free(worklist);
        return 0;
    }
    for (ip = 0; ip < chunk->count; ip++) {
        depths[ip] = -1;
    }
    /* Mark every instruction boundary first, validating that the
       chunk decodes exactly to its end. */
    ip = 0;
    while (ip < chunk->count) {
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        long need;
        long delta;
        analyze.program = program;
        analyze.function = function;
        analyze.scalar_only = scalar_only;
        if (length == 0 ||
            !instruction_effect(&analyze, ip, &need, &delta)) {
            goto done;
        }
        boundary[ip] = 1;
        ip += length;
    }
    /* Every jump target, reachable or not, must be a boundary:
       emission patches all of them. */
    ip = 0;
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        if (freya_opcode_is_jump(opcode)) {
            int64_t target = (int64_t)ip + (int64_t)length +
                             freya_jit_read_i32(chunk, ip + 1);
            if (target < 0 || target >= (int64_t)chunk->count ||
                !boundary[target]) {
                goto done;
            }
        }
        ip += length;
    }
    /* Depth dataflow from the entry. Unreachable instructions keep
       depth -1; emission still emits them (with the depth of the
       preceding reachable instruction as a harmless filler) so jump
       patching stays uniform, and they can never execute because
       every jump target is a reachable boundary checked here. */
    depths[0] = 0;
    worklist[work_count++] = 0;
    while (work_count > 0) {
        size_t offset = worklist[--work_count];
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
        size_t length = freya_bytecode_instruction_length(chunk, offset);
        long need;
        long delta;
        long depth = depths[offset];
        long next_depth;
        size_t successors[2];
        size_t successor_count = 0;
        size_t i;
        analyze.program = program;
        analyze.function = function;
        analyze.scalar_only = scalar_only;
        if (!instruction_effect(&analyze, offset, &need, &delta) ||
            depth < need) {
            goto done;
        }
        if ((size_t)depth > max_depth) {
            max_depth = (size_t)depth;
        }
        next_depth = depth + delta;
        if (next_depth < 0 || next_depth > 4096) {
            goto done;
        }
        if ((size_t)next_depth > max_depth) {
            max_depth = (size_t)next_depth;
        }
        if (opcode == FREYA_OPCODE_RETURN) {
            continue;
        }
        if (freya_opcode_is_jump(opcode)) {
            int64_t target = (int64_t)offset + (int64_t)length +
                             freya_jit_read_i32(chunk, offset + 1);
            if (target < 0 || target >= (int64_t)chunk->count ||
                !boundary[target]) {
                goto done;
            }
            successors[successor_count++] = (size_t)target;
        }
        if (opcode != FREYA_OPCODE_JUMP) {
            if (offset + length >= chunk->count) {
                goto done; /* fallthrough off the end */
            }
            successors[successor_count++] = offset + length;
        }
        for (i = 0; i < successor_count; i++) {
            size_t successor = successors[i];
            if (depths[successor] < 0) {
                depths[successor] = (int32_t)next_depth;
                worklist[work_count++] = successor;
            } else if (depths[successor] != next_depth) {
                goto done; /* inconsistent stack depth at a join */
            }
        }
    }
    if (function->max_locals + max_depth > 8192) {
        goto done;
    }
    if (scalar_only &&
        !freya_jit_scalar_builtin_kinds(program, function, NULL,
                                        max_depth, NULL)) {
        goto done; /* builtin operand kind not proven */
    }
    ok = 1;
    if (max_stack_out != NULL) {
        *max_stack_out = max_depth;
    }
    if (depths_out != NULL) {
        memcpy(depths_out, depths, chunk->count * sizeof *depths);
    }
done:
    free(depths);
    free(boundary);
    free(worklist);
    return ok;
}

#endif /* FREYA_JIT_SUPPORTED */

int freya_jit_analyze(const FreyaCompiledProgram *program,
                      size_t function_index, FreyaJitKind *kind_out,
                      size_t *max_stack_out, int32_t *depths_out) {
#if !FREYA_JIT_SUPPORTED
    (void)program;
    (void)function_index;
    (void)kind_out;
    (void)max_stack_out;
    (void)depths_out;
    return 0;
#else
    if (analyze_path(program, function_index, 1, max_stack_out,
                     depths_out)) {
        if (kind_out != NULL) {
            *kind_out = FREYA_JIT_SCALAR;
        }
        return 1;
    }
    if (analyze_path(program, function_index, 0, max_stack_out,
                     depths_out)) {
        if (kind_out != NULL) {
            *kind_out = FREYA_JIT_GENERAL;
        }
        return 1;
    }
    return 0;
#endif
}

int freya_jit_eligible(const FreyaCompiledProgram *program,
                       size_t function_index, size_t *max_stack_out) {
    return freya_jit_analyze(program, function_index, NULL,
                             max_stack_out, NULL);
}
