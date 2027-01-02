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


/* General-path slot kind inference. The transfer mirrors the
   VM handlers' stack effects and result kinds exactly, and
   records FREYA_KIND_CONFLICT wherever the kind is not stated
   by the producing instruction: a capture slot, the pointee
   of a cell or reference, a generic parameter, a dynamic
   value, a field or element load, and a call result whose
   callee signature does not state a plain kind. A local slot
   keeps its proven kind across calls and path stores, which
   cannot change the root slot's kind; the operations that
   can replace a local -- an ordinary or raw store, a release,
   a method writeback, and reference promotion of the root --
   update or invalidate the proof, so a kind is only ever
   proven for the slot contents execution actually holds.
   The lattice keeps the scalar inference markers: unknown
   is the unreached bottom a join fills from its first
   predecessor, and conflict is the unproven top every
   unstated kind records, so joining a proven kind with an
   unproven one can never keep the proof.
   Entry states cover every entry the native code can take:
   the ordinary call (parameters at their declared kinds, a
   reference parameter as the reference cell it holds,
   captures unknown, the rest void), on-stack replacement at
   a loop head, and a generator or async resume, the last two
   being joins the dataflow already reaches from the entry. */

typedef struct {
    const FreyaCompiledProgram *program;
    const FreyaCompiledFunction *function;
    const uint8_t *inline_check;
    const FreyaJitInlineSite *sites;
    size_t max_stack;
    size_t width;
} GeneralInfer;

static int general_push(GeneralInfer *infer, uint8_t *state,
                        int32_t *depth, uint8_t kind) {
    if (*depth < 0 || (size_t)*depth >= infer->max_stack) {
        return 0;
    }
    state[infer->function->max_locals + (size_t)*depth] = kind;
    (*depth)++;
    return 1;
}

static int general_pop(GeneralInfer *infer, const uint8_t *state,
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

static int general_pop_n(GeneralInfer *infer, const uint8_t *state,
                         int32_t *depth, long count) {
    long i;
    for (i = 0; i < count; i++) {
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
    }
    return 1;
}

/* The kind a plain slot of this kind loads as: LOAD_LOCAL
   dereferences cells and references, so only a plain proven
   kind survives the load. */
static uint8_t general_loaded_kind(uint8_t kind) {
    return freya_jit_kind_is_proven(kind) ||
                   kind == FREYA_TYPE_DYNAMIC
               ? kind
               : (uint8_t)FREYA_KIND_CONFLICT;
}

static int general_integer_family(uint8_t kind) {
    return kind == FREYA_TYPE_INTEGER || kind == FREYA_TYPE_I32 ||
           kind == FREYA_TYPE_U32 || kind == FREYA_TYPE_U64;
}

static int general_float_family(uint8_t kind) {
    return kind == FREYA_TYPE_FLOAT || kind == FREYA_TYPE_F32;
}

/* A method writeback stores the receiver back into the target
   slot's pointee. A plain proven target takes the receiver
   kind; a cell, reference, or unproven target keeps its
   state, because the slot itself still holds the cell. */
static void general_writeback(GeneralInfer *infer, uint8_t *state,
                              uint16_t slot, uint8_t receiver) {
    if (slot != 0xFFFFu && slot < infer->function->max_locals &&
        state[slot] != FREYA_KIND_CONFLICT &&
        state[slot] != FREYA_TYPE_CELL &&
        state[slot] != FREYA_TYPE_REFERENCE) {
        state[slot] = receiver;
    }
}

/* The kind a call to callee pushes: a generator or async
   callee pushes its iterator or future, a reference return
   pushes the reference cell, and any other callee pushes its
   declared return kind. */
static uint8_t general_call_result(
    const FreyaCompiledFunction *callee) {
    if (callee->is_generator) {
        return (uint8_t)FREYA_TYPE_ITERATOR;
    }
    if (callee->is_async) {
        return (uint8_t)FREYA_TYPE_FUTURE;
    }
    if (callee->decl != NULL && callee->decl->return_is_reference) {
        return (uint8_t)FREYA_TYPE_REFERENCE;
    }
    if (callee->return_kind <= FREYA_TYPE_PTR ||
        callee->return_kind == FREYA_TYPE_CALLBACK) {
        return (uint8_t)callee->return_kind;
    }
    return (uint8_t)FREYA_KIND_CONFLICT;
}

static int general_transfer(GeneralInfer *infer, size_t offset,
                            uint8_t *state, int32_t *depth) {
    const FreyaChunk *chunk = &infer->function->chunk;
    FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
    uint8_t kind = FREYA_KIND_CONFLICT;
    uint8_t other = FREYA_KIND_CONFLICT;
    switch (opcode) {
    case FREYA_OPCODE_CONST: {
        uint16_t index = freya_jit_read_u16(chunk, offset + 1);
        if (index >= chunk->constant_count) {
            return 0;
        }
        kind = (uint8_t)chunk->constants[index].kind;
        if (kind > FREYA_TYPE_PTR &&
            kind != FREYA_TYPE_CALLBACK) {
            kind = FREYA_KIND_CONFLICT;
        }
        return general_push(infer, state, depth, kind);
    }
    case FREYA_OPCODE_VOID:
        if (infer->inline_check != NULL &&
            (infer->inline_check[offset] == 6 ||
             infer->inline_check[offset] == 11)) {
            /* Nested splice exit depth decrement, or the
               finalizer drain check after a map or and_then
               splice: the result stays on the stack, no
               slot changes. */
            return 1;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_VOID);
    case FREYA_OPCODE_TRUE:
    case FREYA_OPCODE_FALSE:
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_LOAD_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals) {
            return 0;
        }
        return general_push(infer, state, depth,
                            general_loaded_kind(state[slot]));
    }
    case FREYA_OPCODE_LOAD_RAW_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals) {
            return 0;
        }
        return general_push(infer, state, depth, state[slot]);
    }
    case FREYA_OPCODE_TAKE_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        uint8_t loaded;
        if (slot >= infer->function->max_locals) {
            return 0;
        }
        loaded = general_loaded_kind(state[slot]);
        /* A plain proven slot moves and is void after; a
           cell, reference, or unproven slot keeps its
           state, because the take may have retained a copy
           of a shared pointee and left the cell in place. */
        if (freya_jit_kind_is_proven(state[slot]) &&
            state[slot] != FREYA_TYPE_CELL &&
            state[slot] != FREYA_TYPE_REFERENCE) {
            state[slot] = (uint8_t)FREYA_TYPE_VOID;
        }
        return general_push(infer, state, depth, loaded);
    }
    case FREYA_OPCODE_STORE_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals ||
            !general_pop(infer, state, depth, &kind)) {
            return 0;
        }
        /* The store writes through a cell or reference while
           the stored kind differs, so the slot then keeps
           holding the cell and only its pointee changed. A
           plain slot, or a cell replaced by a cell of the
           same kind, takes the stored kind. */
        if ((state[slot] == FREYA_TYPE_CELL ||
             state[slot] == FREYA_TYPE_REFERENCE) &&
            kind != state[slot]) {
            /* slot kind unchanged */
        } else if (state[slot] == FREYA_KIND_CONFLICT) {
            state[slot] = FREYA_KIND_CONFLICT;
        } else {
            state[slot] = kind;
        }
        return 1;
    }
    case FREYA_OPCODE_STORE_RAW_LOCAL: {
        uint16_t slot = freya_jit_read_u16(chunk, offset + 1);
        if (slot >= infer->function->max_locals ||
            !general_pop(infer, state, depth, &kind)) {
            return 0;
        }
        /* A raw store replaces the value inside a capture
           cell, so a cell slot stays a cell. */
        if (state[slot] != FREYA_TYPE_CELL &&
            state[slot] != FREYA_KIND_CONFLICT) {
            state[slot] = kind;
        } else if (state[slot] == FREYA_KIND_CONFLICT) {
            state[slot] = FREYA_KIND_CONFLICT;
        }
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
        /* The increment writes the pointee payload; the slot
           kind is unchanged on every path. */
        return 1;
    }
    case FREYA_OPCODE_POP:
    case FREYA_OPCODE_JUMP_IF_FALSE:
    case FREYA_OPCODE_YIELD:
    case FREYA_OPCODE_RETURN:
        return general_pop(infer, state, depth, NULL);
    case FREYA_OPCODE_DEFER_PUSH:
        if (infer->inline_check != NULL &&
            infer->inline_check[offset] == 15) {
            /* The flagged registration at the creation
               before this push already consumed the
               captures into the record; the push itself
               moves nothing. */
            return 1;
        }
        return general_pop(infer, state, depth, NULL);
    case FREYA_OPCODE_DEFER_RUN:
        /* The cleanups release the segment locals at or
           above their watermarks and may mutate captured
           cells below them; slot kinds below a watermark
           are unchanged (a capture cell stays a cell), and
           the released slots are void. The watermark of a
           spliced segment sits in the inline area, past
           the caller locals this state names, so only a
           watermark inside the caller locals voids a tail
           of them, and a run of several cleanups voids
           from the smallest watermark, which this
           instruction alone does not name: every plain
           local kind becomes unproven, the sound bound. */
        {
            size_t slot;
            for (slot = 0; slot < infer->function->max_locals;
                 slot++) {
                if (state[slot] != FREYA_TYPE_CELL &&
                    state[slot] != FREYA_TYPE_REFERENCE) {
                    state[slot] = (uint8_t)FREYA_KIND_CONFLICT;
                }
            }
        }
        if (infer->inline_check != NULL &&
            infer->inline_check[offset] == 13) {
            /* The generated discard binds the record above
               the preserved operand: an inline record's
               captures land in the cleanup locals (unproven
               above, exactly as a closure splice binds
               them) and a closure record's closure stands
               on the operand stack for the flagged splice
               after it, which consumes it. Modeling the
               closure operand keeps the depth and the
               operand kinds the body sees exact on both
               forms. */
            return general_push(infer, state, depth,
                                (uint8_t)FREYA_TYPE_FUNCTION);
        }
        return 1;
    case FREYA_OPCODE_DUP:
        if (*depth <= 0) {
            return 0;
        }
        kind = state[infer->function->max_locals +
                     (size_t)*depth - 1];
        return general_push(infer, state, depth, kind);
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
    case FREYA_OPCODE_POW_INTEGER:
    case FREYA_OPCODE_FLOOR_DIV_INTEGER:
        /* Sized numerics share these opcodes and keep their
           kind; plain integer arithmetic states integer. */
        if (!general_pop(infer, state, depth, &other) ||
            !general_pop(infer, state, depth, &kind)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            kind == other && general_integer_family(kind)
                ? kind
                : (uint8_t)FREYA_KIND_CONFLICT);
    case FREYA_OPCODE_ADD_FLOAT:
    case FREYA_OPCODE_SUB_FLOAT:
    case FREYA_OPCODE_MUL_FLOAT:
    case FREYA_OPCODE_DIV_FLOAT:
    case FREYA_OPCODE_POW_FLOAT:
    case FREYA_OPCODE_FLOOR_DIV_FLOAT:
        if (!general_pop(infer, state, depth, &other) ||
            !general_pop(infer, state, depth, &kind)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            kind == other && general_float_family(kind)
                ? kind
                : (uint8_t)FREYA_KIND_CONFLICT);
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
    case FREYA_OPCODE_EQ_ENUM:
    case FREYA_OPCODE_NE_ENUM:
    case FREYA_OPCODE_EQ_RANGE:
    case FREYA_OPCODE_NE_RANGE:
    case FREYA_OPCODE_EQ_TUPLE:
    case FREYA_OPCODE_NE_TUPLE:
    case FREYA_OPCODE_EQ_COLLECTION:
    case FREYA_OPCODE_CONTAINS_COLLECTION:
    case FREYA_OPCODE_CONTAINS_INTEGER:
    case FREYA_OPCODE_CONTAINS_FLOAT:
    case FREYA_OPCODE_CONTAINS_BOOLEAN:
    case FREYA_OPCODE_CONTAINS_STRING:
    case FREYA_OPCODE_CONTAINS_ENUM:
    case FREYA_OPCODE_CONTAINS_RANGE:
    case FREYA_OPCODE_CONTAINS_TUPLE:
    case FREYA_OPCODE_IN_RANGE:
    case FREYA_OPCODE_EQ_IDENTITY:
    case FREYA_OPCODE_NE_IDENTITY:
        if (!general_pop_n(infer, state, depth, 2)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_CONCAT:
    case FREYA_OPCODE_REPEAT_STRING:
    case FREYA_OPCODE_SUBSTRING:
        if (!general_pop_n(infer, state, depth, 2)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_STRING);
    case FREYA_OPCODE_NEG_INTEGER:
    case FREYA_OPCODE_BIT_NOT_INTEGER:
        if (!general_pop(infer, state, depth, &kind)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            general_integer_family(kind)
                ? kind
                : (uint8_t)FREYA_KIND_CONFLICT);
    case FREYA_OPCODE_NEG_FLOAT:
        if (!general_pop(infer, state, depth, &kind)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            general_float_family(kind)
                ? kind
                : (uint8_t)FREYA_KIND_CONFLICT);
    case FREYA_OPCODE_NOT:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_JUMP:
    case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
    case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
        return 1;
    case FREYA_OPCODE_CALL:
    case FREYA_OPCODE_CALL_METHOD: {
        uint16_t callee = freya_jit_read_u16(chunk, offset + 1);
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        if (infer->inline_check != NULL &&
            infer->inline_check[offset]) {
            return 1; /* arguments stay for the splice stores */
        }
        if (callee >= infer->program->function_count ||
            argc != infer->program->functions[callee].arity ||
            *depth < argc) {
            return 0;
        }
        if (opcode == FREYA_OPCODE_CALL_METHOD && argc > 0) {
            kind = state[infer->function->max_locals +
                         (size_t)*depth - argc];
            general_writeback(
                infer, state,
                freya_jit_read_u16(chunk, offset + 5), kind);
        }
        if (!general_pop_n(infer, state, depth, argc)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            general_call_result(
                &infer->program->functions[callee]));
    }
    case FREYA_OPCODE_CALL_VALUE: {
        uint16_t argc = freya_jit_read_u16(chunk, offset + 1);
        if (infer->inline_check != NULL &&
            infer->inline_check[offset] == 2) {
            /* Guarded closure splice: the flagged instruction
               binds the arguments and captures into the inline
               locals and consumes the closure operand, and
               the spliced body follows. The bound slots are
               unproven exactly as capture slots are: an
               argument or capture can be a cell, a reference
               cell, or a plain copy, and only the body loads
               and stores walking those cells are sound. A
               guard miss takes the shared helper and lands
               past the splice with the declared return kind,
               which is the kind the spliced body returns. */
            const FreyaJitInlineSite *site =
                &infer->sites[offset];
            size_t bound = (size_t)argc + site->captures;
            size_t i;
            if (site->candidate < 0 ||
                site->base + bound > infer->function->max_locals ||
                !general_pop_n(infer, state, depth,
                               (long)argc + 1)) {
                return 0;
            }
            for (i = 0; i < bound; i++) {
                state[site->base + i] =
                    (uint8_t)FREYA_KIND_CONFLICT;
            }
            return 1;
        }
        if (!general_pop_n(infer, state, depth, (long)argc + 1)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_KIND_CONFLICT);
    }
    case FREYA_OPCODE_CALL_DYNAMIC: {
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        if (infer->inline_check != NULL &&
            (infer->inline_check[offset] == 5 ||
             infer->inline_check[offset] == 9)) {
            /* Dynamic splice exit: the writeback helper
               moves self into the kept dynamic value and
               releases it; the result stays on the stack
               and no slot kind is proven by it. */
            const FreyaJitInlineSite *site =
                &infer->sites[offset];
            if (site->candidate < 0 ||
                site->base + site->aux >=
                    infer->function->max_locals) {
                return 0;
            }
            state[site->base] = (uint8_t)FREYA_KIND_CONFLICT;
            state[site->base + site->aux] =
                (uint8_t)FREYA_KIND_CONFLICT;
            return 1;
        }
        if (infer->inline_check != NULL &&
            (infer->inline_check[offset] == 3 ||
             infer->inline_check[offset] == 4 ||
             infer->inline_check[offset] == 8)) {
            /* Guarded dynamic splice: the flagged
               instruction binds the retained concrete self
               and the arguments into the inline locals and
               consumes the dynamic operand (keeping it in
               the aux local on a mutable self), and the
               spliced body follows. The bound slots are
               unproven exactly as at a closure splice. A
               guard miss takes the shared helper and lands
               past the splice with the declared return
               kind, which is the kind the spliced body
               returns. */
            const FreyaJitInlineSite *site =
                &infer->sites[offset];
            /* A borrowed splice binds its heap field
               snapshots between self and the arguments, so
               the bound range covers them too. */
            size_t bound = (size_t)argc + 1 +
                           (infer->inline_check[offset] == 8
                                ? freya_jit_borrow_snapshot_count(
                                      site->borrow_decl)
                                : 0);
            size_t i;
            if (site->candidate < 0 ||
                site->base + bound >
                    infer->function->max_locals ||
                !general_pop_n(infer, state, depth,
                               (long)argc + 1)) {
                return 0;
            }
            for (i = 0; i < bound; i++) {
                state[site->base + i] =
                    (uint8_t)FREYA_KIND_CONFLICT;
            }
            if (infer->inline_check[offset] == 4 ||
                infer->inline_check[offset] == 8) {
                if (site->base + site->aux >=
                    infer->function->max_locals) {
                    return 0;
                }
                state[site->base + site->aux] =
                    (uint8_t)FREYA_KIND_CONFLICT;
            }
            return 1;
        }
        if (!general_pop_n(infer, state, depth, (long)argc + 1)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_KIND_CONFLICT);
    }
    case FREYA_OPCODE_CALL_CORE_METHOD: {
        uint16_t argc = freya_jit_read_u16(chunk, offset + 3);
        if (infer->inline_check != NULL &&
            infer->inline_check[offset] == 10) {
            /* Map or and_then splice entry: the receiver
               and callback operands stay for the generated
               stores into the scratch locals, and the
               generated branch, call, and wrap that follow
               carry the result kind. A guard miss takes
               the shared core-method helper and lands past
               the sequence with the enumeration result a
               map builds on either path, or the value an
               and_then returns, which the generated paths
               join at no stronger than conflict. */
            return 1;
        }
        if (argc == 0 || *depth < argc) {
            return 0;
        }
        kind = state[infer->function->max_locals +
                     (size_t)*depth - argc];
        general_writeback(infer, state,
                          freya_jit_read_u16(chunk, offset + 5),
                          kind);
        if (!general_pop_n(infer, state, depth, argc)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_KIND_CONFLICT);
    }
    case FREYA_OPCODE_CALL_STD:
        if (!general_pop_n(infer, state, depth,
                           chunk->code[offset + 2])) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_KIND_CONFLICT);
    case FREYA_OPCODE_CALL_BUILTIN: {
        uint8_t builtin = chunk->code[offset + 1];
        uint8_t argc = chunk->code[offset + 2];
        uint8_t first = FREYA_KIND_CONFLICT;
        if (*depth < argc) {
            return 0;
        }
        if (argc > 0) {
            first = state[infer->function->max_locals +
                          (size_t)*depth - argc];
        }
        if (!general_pop_n(infer, state, depth, argc)) {
            return 0;
        }
        switch ((FreyaBuiltin)builtin) {
        case FREYA_BUILTIN_PRINT:
        case FREYA_BUILTIN_ASSERT:
        case FREYA_BUILTIN_ASSERT_EQ:
        case FREYA_BUILTIN_ASSERT_NE:
        case FREYA_BUILTIN_ASSERT_TRUE:
        case FREYA_BUILTIN_ASSERT_FALSE:
        case FREYA_BUILTIN_PANIC:
            kind = (uint8_t)FREYA_TYPE_VOID;
            break;
        case FREYA_BUILTIN_LEN:
            kind = (uint8_t)FREYA_TYPE_INTEGER;
            break;
        case FREYA_BUILTIN_INTEGER:
            kind = (uint8_t)FREYA_TYPE_INTEGER;
            break;
        case FREYA_BUILTIN_FLOAT:
            kind = (uint8_t)FREYA_TYPE_FLOAT;
            break;
        case FREYA_BUILTIN_I32:
            kind = (uint8_t)FREYA_TYPE_I32;
            break;
        case FREYA_BUILTIN_U32:
            kind = (uint8_t)FREYA_TYPE_U32;
            break;
        case FREYA_BUILTIN_U64:
            kind = (uint8_t)FREYA_TYPE_U64;
            break;
        case FREYA_BUILTIN_F32:
            kind = (uint8_t)FREYA_TYPE_F32;
            break;
        case FREYA_BUILTIN_CHARACTER:
            kind = (uint8_t)FREYA_TYPE_CHARACTER;
            break;
        case FREYA_BUILTIN_ABS_INTEGER:
        case FREYA_BUILTIN_MIN_INTEGER:
        case FREYA_BUILTIN_MAX_INTEGER:
            kind = general_integer_family(first)
                       ? first
                       : (uint8_t)FREYA_KIND_CONFLICT;
            break;
        case FREYA_BUILTIN_ABS_FLOAT:
        case FREYA_BUILTIN_MIN_FLOAT:
        case FREYA_BUILTIN_MAX_FLOAT:
        case FREYA_BUILTIN_SQRT:
        case FREYA_BUILTIN_FLOOR:
        case FREYA_BUILTIN_CEIL:
            kind = general_float_family(first)
                       ? first
                       : (uint8_t)FREYA_KIND_CONFLICT;
            break;
        case FREYA_BUILTIN_POW_FLOAT:
            kind = (uint8_t)FREYA_TYPE_FLOAT;
            break;
        default:
            return 0;
        }
        return general_push(infer, state, depth, kind);
    }
    case FREYA_OPCODE_BUILD_ARRAY:
    case FREYA_OPCODE_BUILD_ARRAY_FUSED:
    case FREYA_OPCODE_BUILD_TUPLE:
    case FREYA_OPCODE_BUILD_TUPLE_FUSED:
    case FREYA_OPCODE_BUILD_STRUCT:
    case FREYA_OPCODE_BUILD_STRUCT_FUSED:
    case FREYA_OPCODE_BUILD_ENUM_FUSED: {
        uint16_t count = freya_jit_read_u16(
            chunk,
            offset + (opcode == FREYA_OPCODE_BUILD_ARRAY ||
                              opcode ==
                                  FREYA_OPCODE_BUILD_ARRAY_FUSED ||
                              opcode == FREYA_OPCODE_BUILD_TUPLE ||
                              opcode ==
                                  FREYA_OPCODE_BUILD_TUPLE_FUSED
                          ? 1
                          : opcode ==
                                    FREYA_OPCODE_BUILD_ENUM_FUSED
                                ? 7
                                : 3));
        if (!general_pop_n(infer, state, depth, count)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            (uint8_t)(opcode == FREYA_OPCODE_BUILD_ARRAY ||
                              opcode ==
                                  FREYA_OPCODE_BUILD_ARRAY_FUSED
                          ? FREYA_TYPE_ARRAY
                          : opcode == FREYA_OPCODE_BUILD_TUPLE ||
                                    opcode ==
                                        FREYA_OPCODE_BUILD_TUPLE_FUSED
                                ? FREYA_TYPE_TUPLE
                                : opcode ==
                                          FREYA_OPCODE_BUILD_ENUM_FUSED
                                      ? FREYA_TYPE_ENUM
                                      : FREYA_TYPE_STRUCT));
    }
    case FREYA_OPCODE_BUILD_COLLECTION: {
        uint16_t count = freya_jit_read_u16(chunk, offset + 2);
        long need = (long)count * (chunk->code[offset + 1] ? 2 : 1);
        if (!general_pop_n(infer, state, depth, need)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            (uint8_t)(chunk->code[offset + 1] ? FREYA_TYPE_MAP
                                               : FREYA_TYPE_SET));
    }
    case FREYA_OPCODE_BUILD_STRING: {
        uint16_t count = freya_jit_read_u16(chunk, offset + 1);
        if (!general_pop_n(infer, state, depth, count)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_STRING);
    }
    case FREYA_OPCODE_BUILD_RANGE:
        if (!general_pop_n(infer, state, depth, 2)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_RANGE);
    case FREYA_OPCODE_BUILD_ENUM:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_ENUM);
    case FREYA_OPCODE_ENUM_TAG:
    case FREYA_OPCODE_RANGE_START:
    case FREYA_OPCODE_RANGE_END:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_INTEGER);
    case FREYA_OPCODE_RANGE_INCLUSIVE:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_BOOLEAN);
    case FREYA_OPCODE_ENUM_PAYLOAD:
    case FREYA_OPCODE_FIELD_LOAD:
    case FREYA_OPCODE_DEREF_REFERENCE:
    case FREYA_OPCODE_AWAIT:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_KIND_CONFLICT);
    case FREYA_OPCODE_MAKE_CELL:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_CELL);
    case FREYA_OPCODE_MAKE_REFERENCE:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_REFERENCE);
    case FREYA_OPCODE_MAKE_DYNAMIC: {
        long need = chunk->code[offset + 1] == FREYA_DYNAMIC_UPCAST
                        ? 2
                        : 3;
        if (!general_pop_n(infer, state, depth, need)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_DYNAMIC);
    }
    case FREYA_OPCODE_MAKE_CLOSURE: {
        uint16_t captures = freya_jit_read_u16(chunk, offset + 3);
        if (!general_pop_n(infer, state, depth, captures)) {
            return 0;
        }
        if (infer->inline_check != NULL &&
            infer->inline_check[offset] == 14) {
            /* Proven-local cleanup registration: the
               captures move into the defer record inline
               and no closure value is built. */
            return 1;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_FUNCTION);
    }
    case FREYA_OPCODE_MAKE_ITERATOR:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_ITERATOR);
    case FREYA_OPCODE_ITER_NEXT:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_ENUM);
    case FREYA_OPCODE_INDEX_LOAD:
    case FREYA_OPCODE_MAP_GET_OR_PROBE:
    case FREYA_OPCODE_MAP_GET_OR_SELECT:
        if (!general_pop_n(infer, state, depth, 2)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_KIND_CONFLICT);
    case FREYA_OPCODE_SLICE_ARRAY:
    case FREYA_OPCODE_SLICE_STRING:
        if (!general_pop_n(infer, state, depth, 3)) {
            return 0;
        }
        return general_push(
            infer, state, depth,
            (uint8_t)(opcode == FREYA_OPCODE_SLICE_ARRAY
                          ? FREYA_TYPE_ARRAY
                          : FREYA_TYPE_STRING));
    case FREYA_OPCODE_FORMAT_VALUE:
    case FREYA_OPCODE_TO_STRING_INTEGER:
    case FREYA_OPCODE_TO_STRING_FLOAT:
    case FREYA_OPCODE_TO_STRING_BOOLEAN:
    case FREYA_OPCODE_TO_STRING_CHARACTER:
        if (!general_pop(infer, state, depth, NULL)) {
            return 0;
        }
        return general_push(infer, state, depth,
                            (uint8_t)FREYA_TYPE_STRING);
    case FREYA_OPCODE_STORE_PATH:
    case FREYA_OPCODE_STORE_PATH_RAW:
    case FREYA_OPCODE_LOAD_PATH:
    case FREYA_OPCODE_TAKE_PATH:
    case FREYA_OPCODE_ENUM_TAG_PATH:
    case FREYA_OPCODE_LOAD_REFERENCE_PATH: {
        uint16_t root = freya_jit_read_u16(chunk, offset + 1);
        uint16_t steps = freya_jit_read_u16(chunk, offset + 3);
        long indexes = 0;
        uint16_t i;
        if (root >= infer->function->max_locals) {
            return 0;
        }
        for (i = 0; i < steps; i++) {
            indexes += chunk->code[offset + 5 + i * 3] == 1 ||
                       chunk->code[offset + 5 + i * 3] == 3;
        }
        if (opcode == FREYA_OPCODE_STORE_PATH ||
            opcode == FREYA_OPCODE_STORE_PATH_RAW) {
            /* The root slot kind is unchanged; only a field
               or element inside it is stored. */
            return general_pop_n(infer, state, depth,
                                 1 + indexes);
        }
        if (!general_pop_n(infer, state, depth, indexes)) {
            return 0;
        }
        if (opcode == FREYA_OPCODE_ENUM_TAG_PATH) {
            return general_push(infer, state, depth,
                                (uint8_t)FREYA_TYPE_INTEGER);
        }
        if (opcode == FREYA_OPCODE_LOAD_REFERENCE_PATH) {
            if (steps == 0) {
                /* Promotion replaces the root slot with the
                   reference cell in place. */
                state[root] = FREYA_KIND_CONFLICT;
            }
            return general_push(infer, state, depth,
                                (uint8_t)FREYA_TYPE_REFERENCE);
        }
        return general_push(
            infer, state, depth,
            steps == 0 ? general_loaded_kind(state[root])
                       : (uint8_t)FREYA_KIND_CONFLICT);
    }
    default:
        return 0;
    }
}

uint8_t *freya_jit_general_kind_states(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *function,
    const FreyaJitInlined *inlined, const int32_t *depths,
    size_t max_stack) {
    const FreyaChunk *chunk = &function->chunk;
    GeneralInfer infer;
    uint8_t *states = NULL;
    uint8_t *out_state = NULL;
    size_t *worklist = NULL;
    uint8_t *queued = NULL;
    size_t work_count = 0;
    size_t i;
    if (chunk->count == 0 || depths == NULL ||
        function->arity + function->capture_count >
            function->max_locals) {
        return NULL;
    }
    infer.program = program;
    infer.function = function;
    infer.inline_check =
        inlined != NULL ? inlined->inline_check : NULL;
    infer.sites = inlined != NULL ? inlined->sites : NULL;
    infer.max_stack = max_stack;
    infer.width = function->max_locals + max_stack;
    if (infer.width == 0 ||
        chunk->count > (size_t)64 * 1024 * 1024 / infer.width) {
        return NULL; /* state table bound: keep every check */
    }
    states = (uint8_t *)malloc(chunk->count * infer.width);
    out_state = (uint8_t *)malloc(infer.width);
    worklist = (size_t *)malloc(chunk->count * sizeof *worklist);
    queued = (uint8_t *)calloc(chunk->count, 1);
    if (states == NULL || out_state == NULL || worklist == NULL ||
        queued == NULL) {
        goto fail;
    }
    memset(states, FREYA_KIND_UNKNOWN, chunk->count * infer.width);
    for (i = 0; i < function->max_locals; i++) {
        if (i < function->arity) {
            const FreyaIrParam *param = NULL;
            FreyaTypeKind declared = function->param_kinds[i];
            if (function->decl != NULL &&
                i < function->decl->params.count) {
                param = (const FreyaIrParam *)freya_vec_get(
                    &function->decl->params, i);
            }
            if (param != NULL && param->is_reference) {
                states[i] = (uint8_t)FREYA_TYPE_REFERENCE;
            } else if (declared <= FREYA_TYPE_PTR ||
                       declared == FREYA_TYPE_CALLBACK) {
                states[i] = (uint8_t)declared;
            }
        } else if (i >= function->arity + function->capture_count) {
            states[i] = (uint8_t)FREYA_TYPE_VOID;
        } else {
            /* Capture slots are unproven, never unknown: a
               mutable capture is a shared cell, a reference
               capture the reference cell (inside a capture
               cell when the binding can rebind), and an
               immutable one a plain copy. Unknown is the
               unreached bottom a join fills and a store
               overwrites, so an unknown capture slot would
               turn proven after the first ordinary store
               and a later load would copy the cell itself
               as the pointee. Conflict keeps every load,
               store, and rebind on the cell-walking path. */
            states[i] = (uint8_t)FREYA_KIND_CONFLICT;
        }
    }
    worklist[work_count++] = 0;
    queued[0] = 1;
    while (work_count > 0) {
        size_t offset = worklist[--work_count];
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
        size_t length =
            freya_bytecode_instruction_length(chunk, offset);
        int32_t depth = depths[offset];
        int32_t entry_depth = depth;
        size_t successors[3];
        size_t successor_count = 0;
        size_t miss_successor = SIZE_MAX;
        queued[offset] = 0;
        if (length == 0 || depth < 0 ||
            (size_t)depth > max_stack) {
            goto fail;
        }
        memcpy(out_state, states + offset * infer.width,
               infer.width);
        if (!general_transfer(&infer, offset, out_state, &depth)) {
            goto fail;
        }
        if (opcode == FREYA_OPCODE_RETURN) {
            continue;
        }
        if (freya_opcode_is_jump(opcode)) {
            int64_t target = (int64_t)offset + (int64_t)length +
                             freya_jit_read_i32(chunk, offset + 1);
            if (target < 0 || target >= (int64_t)chunk->count) {
                goto fail;
            }
            successors[successor_count++] = (size_t)target;
        }
        if (opcode != FREYA_OPCODE_JUMP) {
            if (offset + length >= chunk->count) {
                goto fail;
            }
            successors[successor_count++] = offset + length;
        }
        if (infer.inline_check != NULL &&
            (infer.inline_check[offset] == 2 ||
             infer.inline_check[offset] == 3 ||
             infer.inline_check[offset] == 4 ||
             infer.inline_check[offset] == 8) &&
            infer.sites[offset].miss_offset != 0) {
            /* Not the last candidate: a guard miss reaches
               the next flagged instruction with the operand
               stack and locals exactly as they were here, so
               its body proves kinds like the first body, and
               the chain proves every later candidate the
               same way through its own miss edge. */
            miss_successor = infer.sites[offset].miss_offset;
            successors[successor_count++] = miss_successor;
        }
        for (i = 0; i < successor_count; i++) {
            size_t successor = successors[i];
            uint8_t *state = states + successor * infer.width;
            const uint8_t *from = out_state;
            int32_t from_depth = depth;
            int changed = 0;
            size_t slot;
            if (successor == miss_successor) {
                from = states + offset * infer.width;
                from_depth = entry_depth;
            }
            if (depths[successor] != from_depth) {
                goto fail;
            }
            for (slot = 0; slot < function->max_locals; slot++) {
                uint8_t joined =
                    kind_join(state[slot], from[slot]);
                if (joined != state[slot]) {
                    state[slot] = joined;
                    changed = 1;
                }
            }
            for (slot = 0; slot < (size_t)from_depth; slot++) {
                size_t at = function->max_locals + slot;
                uint8_t joined = kind_join(state[at], from[at]);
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
    free(out_state);
    free(worklist);
    free(queued);
    return states;
fail:
    free(states);
    free(out_state);
    free(worklist);
    free(queued);
    return NULL;
}

#endif /* FREYA_JIT_SUPPORTED */
