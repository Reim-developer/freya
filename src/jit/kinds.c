#include "freya/jit.h"

#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Operand kind inference for the scalar builtins. Eligibility
   (eligibility.c) admits CALL_BUILTIN on the scalar path only
   for the shapes below, and both scalar emitters re-run the
   inference on the chunk they emit, inlined callees included,
   to learn the proven operand kind print materializes. */

#if FREYA_JIT_SUPPORTED

/* The builtins the scalar path emits, and the operand kinds
   each one requires. The builtin id alone does not state the
   operand kind: print takes integer, float, or boolean here
   (a string, character, or sized numeric operand keeps the
   function on the general path, where the shared handler
   formats it), assert takes boolean with no message argument
   (the message is a string), abs and min/max share their ids
   with the sized numerics (abs of the i32 minimum overflows
   where abs of the same bits as integer does not), and sqrt,
   floor, and ceil share theirs with f32. Eligibility therefore
   proves the operand kind by dataflow before the scalar path
   may emit any of them; every other builtin declines. */
int freya_jit_scalar_builtin_shape(uint8_t builtin, uint8_t argc) {
    switch ((FreyaBuiltin)builtin) {
    case FREYA_BUILTIN_PRINT:
    case FREYA_BUILTIN_ASSERT:
    case FREYA_BUILTIN_ABS_INTEGER:
    case FREYA_BUILTIN_ABS_FLOAT:
    case FREYA_BUILTIN_SQRT:
    case FREYA_BUILTIN_FLOOR:
    case FREYA_BUILTIN_CEIL:
        return argc == 1;
    case FREYA_BUILTIN_MIN_INTEGER:
    case FREYA_BUILTIN_MIN_FLOAT:
    case FREYA_BUILTIN_MAX_INTEGER:
    case FREYA_BUILTIN_MAX_FLOAT:
        return argc == 2;
    default:
        return 0;
    }
}

#define FREYA_KIND_UNKNOWN 0xff
#define FREYA_KIND_CONFLICT 0xfe

static uint8_t kind_join(uint8_t left, uint8_t right) {
    if (left == FREYA_KIND_UNKNOWN) {
        return right;
    }
    if (right == FREYA_KIND_UNKNOWN || left == right) {
        return left;
    }
    return FREYA_KIND_CONFLICT;
}

/* One inference state: the kind of every local slot followed
   by the kind of every operand-stack slot below the depth.
   States live per bytecode offset; only reachable offsets get
   one. The transfer mirrors the scalar subset exactly: a typed
   opcode produces its stated kind, a call produces the callee
   return kind, and a builtin produces void for print and
   assert and its operand kind otherwise. Operand validation
   runs after the fixpoint, on the joined state, so a kind
   arriving on a later predecessor cannot slip past. */
typedef struct {
    const FreyaCompiledProgram *program;
    const FreyaCompiledFunction *function;
    const uint8_t *inline_check;
    size_t max_stack;
    size_t width; /* locals plus max_stack */
    uint8_t *states; /* chunk count states, or NULL entries */
    int32_t *depths; /* operand depth per offset, -1 unreached */
} KindInfer;

static int kind_push(KindInfer *infer, uint8_t *state,
                     int32_t *depth, uint8_t kind) {
    if (*depth < 0 || (size_t)*depth >= infer->max_stack) {
        return 0;
    }
    state[infer->function->max_locals + (size_t)*depth] = kind;
    (*depth)++;
    return 1;
}

static int kind_pop(KindInfer *infer, const uint8_t *state,
                    int32_t *depth, uint8_t *kind_out) {
    if (*depth <= 0) {
        return 0;
    }
    (*depth)--;
    if (kind_out != NULL) {
        *kind_out =
            state[infer->function->max_locals + (size_t)*depth];
    }
    return 1;
}

/* Applies one instruction to a state copy. Returns 0 when the
   instruction is outside the scalar subset or the stack shape
   is impossible; the depth dataflow in analyze_path has
   already proven both for an ordinary chunk, so a failure
   here is the transformed chunk disagreeing with itself and
   compilation declines rather than guessing. */
static int kind_transfer(KindInfer *infer, size_t offset,
                         uint8_t *state, int32_t *depth) {
    const FreyaChunk *chunk = &infer->function->chunk;
    FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
    uint8_t kind = FREYA_KIND_UNKNOWN;
    switch (opcode) {
    case FREYA_OPCODE_CONST: {
        uint16_t index = freya_jit_read_u16(chunk, offset + 1);
        if (index >= chunk->constant_count) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)chunk->constants[index].kind);
    }
    case FREYA_OPCODE_VOID:
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_VOID);
    case FREYA_OPCODE_TRUE:
    case FREYA_OPCODE_FALSE:
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_LOAD_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals) {
            return 0;
        }
        return kind_push(infer, state, depth, state[slot]);
    }
    case FREYA_OPCODE_STORE_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals ||
            !kind_pop(infer, state, depth, &kind)) {
            return 0;
        }
        state[slot] = kind;
        return 1;
    }
    case FREYA_OPCODE_RELEASE_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals) {
            return 0;
        }
        state[slot] = (uint8_t)FREYA_TYPE_VOID;
        return 1;
    }
    case FREYA_OPCODE_INC_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals) {
            return 0;
        }
        state[slot] = (uint8_t)FREYA_TYPE_INTEGER;
        return 1;
    }
    case FREYA_OPCODE_POP:
    case FREYA_OPCODE_JUMP_IF_FALSE:
        return kind_pop(infer, state, depth, NULL);
    case FREYA_OPCODE_DUP:
        if (*depth <= 0) {
            return 0;
        }
        kind = state[infer->function->max_locals +
                     (size_t)*depth - 1];
        return kind_push(infer, state, depth, kind);
    case FREYA_OPCODE_ADD_INTEGER:
    case FREYA_OPCODE_SUB_INTEGER:
    case FREYA_OPCODE_MUL_INTEGER:
    case FREYA_OPCODE_DIV_INTEGER:
    case FREYA_OPCODE_MOD_INTEGER:
    case FREYA_OPCODE_BIT_AND_INTEGER:
    case FREYA_OPCODE_BIT_OR_INTEGER:
    case FREYA_OPCODE_BIT_XOR_INTEGER:
    case FREYA_OPCODE_SHL_INTEGER:
    case FREYA_OPCODE_SHR_INTEGER:
        if (!kind_pop(infer, state, depth, NULL) ||
            !kind_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_INTEGER);
    case FREYA_OPCODE_ADD_FLOAT:
    case FREYA_OPCODE_SUB_FLOAT:
    case FREYA_OPCODE_MUL_FLOAT:
    case FREYA_OPCODE_DIV_FLOAT:
        if (!kind_pop(infer, state, depth, NULL) ||
            !kind_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_FLOAT);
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
        if (!kind_pop(infer, state, depth, NULL) ||
            !kind_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_NEG_INTEGER:
    case FREYA_OPCODE_BIT_NOT_INTEGER:
        if (!kind_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_INTEGER);
    case FREYA_OPCODE_NEG_FLOAT:
        if (!kind_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_FLOAT);
    case FREYA_OPCODE_NOT:
        if (!kind_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return kind_push(infer, state, depth,
                         (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_JUMP:
    case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
    case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
        return 1;
    case FREYA_OPCODE_CALL: {
        uint16_t callee = freya_jit_read_u16(chunk, offset + 1);
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        uint16_t i;
        if (infer->inline_check != NULL &&
            infer->inline_check[offset]) {
            return 1; /* arguments stay for the splice stores */
        }
        if (callee >= infer->program->function_count ||
            argc != infer->program->functions[callee].arity) {
            return 0;
        }
        for (i = 0; i < argc; i++) {
            if (!kind_pop(infer, state, depth, NULL)) {
                return 0;
            }
        }
        return kind_push(
            infer, state, depth,
            (uint8_t)infer->program->functions[callee].return_kind);
    }
    case FREYA_OPCODE_CALL_BUILTIN: {
        uint8_t builtin = chunk->code[offset + 1];
        uint8_t argc = chunk->code[offset + 2];
        uint8_t result;
        uint8_t i;
        if (!freya_jit_scalar_builtin_shape(builtin, argc)) {
            return 0;
        }
        for (i = 0; i < argc; i++) {
            if (!kind_pop(infer, state, depth, NULL)) {
                return 0;
            }
        }
        switch ((FreyaBuiltin)builtin) {
        case FREYA_BUILTIN_PRINT:
        case FREYA_BUILTIN_ASSERT:
            result = (uint8_t)FREYA_TYPE_VOID;
            break;
        case FREYA_BUILTIN_ABS_INTEGER:
        case FREYA_BUILTIN_MIN_INTEGER:
        case FREYA_BUILTIN_MAX_INTEGER:
            result = (uint8_t)FREYA_TYPE_INTEGER;
            break;
        default:
            result = (uint8_t)FREYA_TYPE_FLOAT;
            break;
        }
        return kind_push(infer, state, depth, result);
    }
    case FREYA_OPCODE_RETURN:
        return kind_pop(infer, state, depth, NULL);
    default:
        return 0;
    }
}

int freya_jit_scalar_builtin_kinds(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *function,
    const uint8_t *inline_check, size_t max_stack,
    uint8_t *kinds_out) {
    const FreyaChunk *chunk = &function->chunk;
    KindInfer infer;
    size_t *worklist;
    uint8_t *queued;
    uint8_t *out_state;
    size_t work_count = 0;
    size_t ip;
    size_t i;
    int ok = 0;
    if (chunk->count == 0 || function->arity > function->max_locals) {
        return 0;
    }
    if (kinds_out != NULL) {
        for (ip = 0; ip < chunk->count; ip++) {
            kinds_out[ip] = (uint8_t)FREYA_TYPE_INTEGER;
        }
    }
    /* A chunk with no builtin needs no proof; the common hot
       helper pays one decode scan, not a dataflow. */
    ip = 0;
    while (ip < chunk->count) {
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        if (length == 0) {
            return 0;
        }
        if ((FreyaOpcode)chunk->code[ip] ==
            FREYA_OPCODE_CALL_BUILTIN) {
            break;
        }
        ip += length;
    }
    if (ip >= chunk->count) {
        return 1;
    }
    infer.program = program;
    infer.function = function;
    infer.inline_check = inline_check;
    infer.max_stack = max_stack;
    infer.width = function->max_locals + max_stack;
    if (infer.width == 0 ||
        chunk->count > (size_t)64 * 1024 * 1024 / infer.width) {
        return 0; /* state table bound: stay on the general path */
    }
    infer.states = (uint8_t *)malloc(chunk->count * infer.width);
    infer.depths =
        (int32_t *)malloc(chunk->count * sizeof *infer.depths);
    worklist = (size_t *)malloc(chunk->count * sizeof *worklist);
    queued = (uint8_t *)calloc(chunk->count, 1);
    out_state = (uint8_t *)malloc(infer.width);
    if (infer.states == NULL || infer.depths == NULL ||
        worklist == NULL || queued == NULL || out_state == NULL) {
        goto done;
    }
    memset(infer.states, FREYA_KIND_UNKNOWN,
           chunk->count * infer.width);
    for (ip = 0; ip < chunk->count; ip++) {
        infer.depths[ip] = -1;
    }
    for (i = 0; i < function->max_locals; i++) {
        infer.states[i] = i < function->arity
                              ? (uint8_t)function->param_kinds[i]
                              : (uint8_t)FREYA_TYPE_VOID;
    }
    infer.depths[0] = 0;
    worklist[work_count++] = 0;
    queued[0] = 1;
    while (work_count > 0) {
        size_t offset = worklist[--work_count];
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
        size_t length = freya_bytecode_instruction_length(chunk, offset);
        int32_t depth = infer.depths[offset];
        size_t successors[2];
        size_t successor_count = 0;
        queued[offset] = 0;
        if (length == 0) {
            goto done;
        }
        memcpy(out_state, infer.states + offset * infer.width,
               infer.width);
        if (!kind_transfer(&infer, offset, out_state, &depth)) {
            goto done;
        }
        if (opcode == FREYA_OPCODE_RETURN) {
            continue;
        }
        if (freya_opcode_is_jump(opcode)) {
            int64_t target = (int64_t)offset + (int64_t)length +
                             freya_jit_read_i32(chunk, offset + 1);
            if (target < 0 || target >= (int64_t)chunk->count) {
                goto done;
            }
            successors[successor_count++] = (size_t)target;
        }
        if (opcode != FREYA_OPCODE_JUMP) {
            if (offset + length >= chunk->count) {
                goto done;
            }
            successors[successor_count++] = offset + length;
        }
        for (i = 0; i < successor_count; i++) {
            size_t successor = successors[i];
            uint8_t *state =
                infer.states + successor * infer.width;
            int changed = 0;
            size_t slot;
            if (infer.depths[successor] < 0) {
                infer.depths[successor] = depth;
                changed = 1;
            } else if (infer.depths[successor] != depth) {
                goto done;
            }
            for (slot = 0; slot < function->max_locals; slot++) {
                uint8_t joined = kind_join(state[slot],
                                           out_state[slot]);
                if (joined != state[slot]) {
                    state[slot] = joined;
                    changed = 1;
                }
            }
            for (slot = 0; slot < (size_t)depth; slot++) {
                size_t at = function->max_locals + slot;
                uint8_t joined = kind_join(state[at], out_state[at]);
                if (joined != state[at]) {
                    state[at] = joined;
                    changed = 1;
                }
            }
            if (changed && !queued[successor]) {
                worklist[work_count++] = successor;
                queued[successor] = 1;
            }
        }
    }
    /* Validate every reachable builtin against its joined
       operand kinds, and record the first operand kind for
       emission. */
    ip = 0;
    while (ip < chunk->count) {
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        if (length == 0) {
            goto done;
        }
        if ((FreyaOpcode)chunk->code[ip] ==
                FREYA_OPCODE_CALL_BUILTIN &&
            infer.depths[ip] >= 0) {
            uint8_t builtin = chunk->code[ip + 1];
            uint8_t argc = chunk->code[ip + 2];
            const uint8_t *state = infer.states + ip * infer.width;
            int32_t depth = infer.depths[ip];
            uint8_t first;
            uint8_t second = FREYA_KIND_UNKNOWN;
            if (!freya_jit_scalar_builtin_shape(builtin, argc) ||
                depth < argc) {
                goto done;
            }
            first = state[function->max_locals +
                          (size_t)depth - argc];
            if (argc == 2) {
                second = state[function->max_locals +
                               (size_t)depth - 1];
            }
            switch ((FreyaBuiltin)builtin) {
            case FREYA_BUILTIN_PRINT:
                if (first != FREYA_TYPE_INTEGER &&
                    first != FREYA_TYPE_FLOAT &&
                    first != FREYA_TYPE_BOOLEAN) {
                    goto done;
                }
                break;
            case FREYA_BUILTIN_ASSERT:
                if (first != FREYA_TYPE_BOOLEAN) {
                    goto done;
                }
                break;
            case FREYA_BUILTIN_ABS_INTEGER:
            case FREYA_BUILTIN_MIN_INTEGER:
            case FREYA_BUILTIN_MAX_INTEGER:
                if (first != FREYA_TYPE_INTEGER ||
                    (argc == 2 && second != FREYA_TYPE_INTEGER)) {
                    goto done;
                }
                break;
            default: /* abs/min/max float, sqrt, floor, ceil */
                if (first != FREYA_TYPE_FLOAT ||
                    (argc == 2 && second != FREYA_TYPE_FLOAT)) {
                    goto done;
                }
                break;
            }
            if (kinds_out != NULL) {
                kinds_out[ip] = first;
            }
        }
        ip += length;
    }
    ok = 1;
done:
    free(infer.states);
    free(infer.depths);
    free(worklist);
    free(queued);
    free(out_state);
    return ok;
}

#endif /* FREYA_JIT_SUPPORTED */
