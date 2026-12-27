#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Small-callee inlining for the scalar path, done as a bytecode
   transform before either scalar emitter runs, so both
   architectures share one implementation and one set of rules.

   A call site is inlined when the callee is scalar-eligible, is a
   leaf (its chunk contains no CALL, so inlining cannot recurse or
   nest), and is small. The callee chunk is spliced into the caller
   chunk with its locals remapped into an inline area after the
   caller's locals (shared by every site, since a leaf body cannot
   re-enter), its constants appended, its jumps relocated, and each
   RETURN rewritten as a jump to just after the splice, leaving the
   result on the operand stack exactly where a call would.

   Two things must not change observably. The recursion depth
   limit: the original CALL instruction stays in the transformed
   chunk flagged in inline_check, and the emitters emit only the
   depth check for it. Diagnostics: error_function/error_offset map
   every transformed offset back to the function and bytecode
   offset it came from, so an overflow inside an inlined body is
   reported in the callee at the callee's own span, and the depth
   check is reported at the call site in the caller.

   The one deliberate difference is accounting: an inlined call
   does not increment the JIT call counter, because no call
   happens. */

#define FREYA_JIT_INLINE_MAX_CALLEE_BYTES 96
#define FREYA_JIT_INLINE_MAX_CALLEE_LOCALS 16
#define FREYA_JIT_INLINE_MAX_TOTAL_BYTES 2048

typedef struct {
    uint8_t *code;
    size_t count;
    size_t capacity;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
} Builder;

static int builder_reserve(Builder *builder, size_t extra) {
    size_t needed = builder->count + extra;
    size_t capacity;
    uint8_t *code;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
    if (needed <= builder->capacity) {
        return 1;
    }
    capacity = builder->capacity == 0 ? 256 : builder->capacity;
    while (capacity < needed) {
        capacity *= 2;
    }
    code = (uint8_t *)realloc(builder->code, capacity);
    error_function = (uint32_t *)realloc(
        builder->error_function, capacity * sizeof *error_function);
    error_offset = (uint32_t *)realloc(
        builder->error_offset, capacity * sizeof *error_offset);
    inline_check =
        (uint8_t *)realloc(builder->inline_check, capacity);
    if (code == NULL || error_function == NULL ||
        error_offset == NULL || inline_check == NULL) {
        /* Keep whichever allocations succeeded so the caller can
           free them all through the builder. */
        if (code != NULL) builder->code = code;
        if (error_function != NULL)
            builder->error_function = error_function;
        if (error_offset != NULL)
            builder->error_offset = error_offset;
        if (inline_check != NULL)
            builder->inline_check = inline_check;
        return 0;
    }
    builder->code = code;
    builder->error_function = error_function;
    builder->error_offset = error_offset;
    builder->inline_check = inline_check;
    builder->capacity = capacity;
    return 1;
}

static int builder_emit(Builder *builder, const uint8_t *bytes,
                        size_t count, uint32_t function,
                        uint32_t offset) {
    size_t i;
    if (!builder_reserve(builder, count)) {
        return 0;
    }
    memcpy(builder->code + builder->count, bytes, count);
    for (i = 0; i < count; i++) {
        builder->error_function[builder->count + i] = function;
        builder->error_offset[builder->count + i] = offset;
        builder->inline_check[builder->count + i] = 0;
    }
    builder->count += count;
    return 1;
}

static void builder_free(Builder *builder) {
    free(builder->code);
    free(builder->error_function);
    free(builder->error_offset);
    free(builder->inline_check);
    memset(builder, 0, sizeof *builder);
}

/* Whether the callee may be inlined, and its proven operand-stack
   bound when it may. */
static int callee_inlinable(const FreyaCompiledProgram *program,
                            size_t caller_index, size_t callee_index,
                            uint16_t argc, size_t *max_stack_out) {
    const FreyaCompiledFunction *callee;
    FreyaJitKind kind = FREYA_JIT_NONE;
    size_t max_stack = 0;
    size_t ip = 0;
    int32_t *depths;
    int ok;
    if (callee_index == caller_index ||
        callee_index >= program->function_count) {
        return 0;
    }
    callee = &program->functions[callee_index];
    /* noinline() is honored unconditionally; inline() raises
       the size and locals budgets fourfold. Both remain
       hints within the leaf/scalar rules below: a callee
       that calls anything still cannot be spliced. */
    if (callee->inline_hint < 0) {
        return 0;
    }
    if (callee->is_generator || callee->is_async ||
        callee->is_foreign || callee->is_native ||
        callee->arity != argc ||
        callee->capture_count != 0 ||
        callee->chunk.count >
            (size_t)FREYA_JIT_INLINE_MAX_CALLEE_BYTES *
                (callee->inline_hint > 0 ? 4 : 1) ||
        callee->max_locals >
            (size_t)FREYA_JIT_INLINE_MAX_CALLEE_LOCALS *
                (callee->inline_hint > 0 ? 4 : 1)) {
        return 0;
    }
    while (ip < callee->chunk.count) {
        size_t length =
            freya_bytecode_instruction_length(&callee->chunk, ip);
        if ((FreyaOpcode)callee->chunk.code[ip] ==
                FREYA_OPCODE_CALL ||
            length > 5) {
            return 0; /* leaf only: no nesting, no recursion */
        }
        ip += length;
    }
    depths = (int32_t *)malloc(
        (callee->chunk.count == 0 ? 1 : callee->chunk.count) *
        sizeof *depths);
    if (depths == NULL) {
        return 0;
    }
    ok = freya_jit_analyze(program, callee_index, &kind, &max_stack,
                           depths);
    free(depths);
    if (!ok || kind != FREYA_JIT_SCALAR) {
        return 0;
    }
    *max_stack_out = max_stack;
    return 1;
}

void freya_jit_inlined_free(FreyaJitInlined *inlined) {
    if (inlined == NULL) {
        return;
    }
    free(inlined->chunk.code);
    free(inlined->chunk.constants);
    free(inlined->error_function);
    free(inlined->error_offset);
    free(inlined->inline_check);
    memset(inlined, 0, sizeof *inlined);
}

int freya_jit_inline_small_callees(const FreyaCompiledProgram *program,
                                   size_t function_index,
                                   size_t caller_max_stack,
                                   FreyaJitInlined *out) {
    const FreyaCompiledFunction *caller =
        &program->functions[function_index];
    const FreyaChunk *chunk = &caller->chunk;
    Builder builder;
    FreyaValue *constants = NULL;
    size_t constant_count = 0;
    size_t constant_capacity = 0;
    size_t inline_locals = 0;
    size_t inline_stack_extra = 0;
    size_t inlined_bytes = 0;
    size_t sites = 0;
    size_t ip = 0;
    memset(out, 0, sizeof *out);
    memset(&builder, 0, sizeof builder);
    /* Constants start as the caller's; each inlined callee's are
       appended (per site, which is bounded by the byte budget). */
    constant_capacity = chunk->constant_count + 16;
    constants = (FreyaValue *)malloc(constant_capacity *
                                     sizeof *constants);
    if (constants == NULL) {
        return 0;
    }
    if (chunk->constant_count > 0) {
        memcpy(constants, chunk->constants,
               chunk->constant_count * sizeof *constants);
    }
    constant_count = chunk->constant_count;

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        if (opcode == FREYA_OPCODE_CALL &&
            ip + length < chunk->count &&
            inlined_bytes < FREYA_JIT_INLINE_MAX_TOTAL_BYTES) {
            uint16_t callee_index = freya_jit_read_u16(chunk, ip + 1);
            uint16_t argc = freya_jit_read_u16(chunk, ip + 3);
            size_t callee_max_stack = 0;
            if (callee_inlinable(program, function_index,
                                 callee_index, argc,
                                 &callee_max_stack)) {
                const FreyaCompiledFunction *callee =
                    &program->functions[callee_index];
                const FreyaChunk *callee_chunk = &callee->chunk;
                size_t base = caller->max_locals;
                size_t const_base = constant_count;
                size_t splice_start;
                size_t *offset_map;
                size_t cip;
                size_t i;
                int failed = 0;
                /* Append the callee constants. */
                if (constant_count + callee_chunk->constant_count >
                    constant_capacity) {
                    size_t capacity = constant_capacity * 2 +
                                      callee_chunk->constant_count;
                    FreyaValue *grown = (FreyaValue *)realloc(
                        constants, capacity * sizeof *grown);
                    if (grown == NULL) {
                        goto fail;
                    }
                    constants = grown;
                    constant_capacity = capacity;
                }
                if (callee_chunk->constant_count > 0) {
                    memcpy(constants + constant_count,
                           callee_chunk->constants,
                           callee_chunk->constant_count *
                               sizeof *constants);
                }
                constant_count += callee_chunk->constant_count;
                if (const_base + callee_chunk->constant_count >
                    65536) {
                    goto fail;
                }
                offset_map = (size_t *)malloc(
                    (callee_chunk->count + 1) * sizeof *offset_map);
                if (offset_map == NULL) {
                    goto fail;
                }
                /* The flagged CALL: depth check only. */
                if (!builder_emit(&builder, chunk->code + ip, length,
                                  (uint32_t)function_index,
                                  (uint32_t)ip)) {
                    free(offset_map);
                    goto fail;
                }
                builder.inline_check[builder.count - length] = 1;
                /* Store arguments into the inline locals, top of
                   stack last argument first. */
                for (i = argc; i-- > 0;) {
                    uint8_t store[3];
                    uint16_t slot = (uint16_t)(base + i);
                    store[0] = (uint8_t)FREYA_OPCODE_STORE_LOCAL;
                    store[1] = (uint8_t)(slot & 0xff);
                    store[2] = (uint8_t)(slot >> 8);
                    if (!builder_emit(&builder, store, 3,
                                      (uint32_t)function_index,
                                      (uint32_t)ip)) {
                        failed = 1;
                        break;
                    }
                }
                /* Zero the remaining callee locals, as a fresh
                   frame would. */
                for (i = callee->arity;
                     !failed && i < callee->max_locals; i++) {
                    uint8_t zero[4];
                    uint16_t slot = (uint16_t)(base + i);
                    zero[0] = (uint8_t)FREYA_OPCODE_VOID;
                    zero[1] = (uint8_t)FREYA_OPCODE_STORE_LOCAL;
                    zero[2] = (uint8_t)(slot & 0xff);
                    zero[3] = (uint8_t)(slot >> 8);
                    if (!builder_emit(&builder, zero, 4,
                                      (uint32_t)function_index,
                                      (uint32_t)ip)) {
                        failed = 1;
                    }
                }
                splice_start = builder.count;
                /* Map callee offsets to transformed offsets;
                   RETURN (1 byte) becomes JUMP (5 bytes). */
                {
                    size_t at = splice_start;
                    cip = 0;
                    while (cip < callee_chunk->count) {
                        FreyaOpcode cop =
                            (FreyaOpcode)callee_chunk->code[cip];
                        size_t clen =
                            freya_bytecode_instruction_length(
                                callee_chunk, cip);
                        offset_map[cip] = at;
                        at += cop == FREYA_OPCODE_RETURN ? 5 : clen;
                        cip += clen;
                    }
                    offset_map[callee_chunk->count] = at;
                }
                cip = 0;
                while (!failed && cip < callee_chunk->count) {
                    FreyaOpcode cop =
                        (FreyaOpcode)callee_chunk->code[cip];
                    size_t clen = freya_bytecode_instruction_length(
                        callee_chunk, cip);
                    uint8_t bytes[5];
                    size_t emit_len = clen;
                    memcpy(bytes, callee_chunk->code + cip,
                           clen <= sizeof bytes ? clen
                                                : sizeof bytes);
                    if (cop == FREYA_OPCODE_RETURN) {
                        int32_t rel = (int32_t)(
                            offset_map[callee_chunk->count] -
                            (offset_map[cip] + 5));
                        bytes[0] = (uint8_t)FREYA_OPCODE_JUMP;
                        memcpy(bytes + 1, &rel, 4);
                        emit_len = 5;
                    } else if (cop == FREYA_OPCODE_LOAD_LOCAL ||
                               cop == FREYA_OPCODE_STORE_LOCAL ||
                               cop == FREYA_OPCODE_INC_LOCAL) {
                        uint16_t slot = (uint16_t)(
                            base +
                            freya_jit_read_u16(callee_chunk, cip + 1));
                        bytes[1] = (uint8_t)(slot & 0xff);
                        bytes[2] = (uint8_t)(slot >> 8);
                    } else if (cop == FREYA_OPCODE_CONST) {
                        uint16_t index = (uint16_t)(
                            const_base +
                            freya_jit_read_u16(callee_chunk, cip + 1));
                        bytes[1] = (uint8_t)(index & 0xff);
                        bytes[2] = (uint8_t)(index >> 8);
                    } else if (freya_opcode_is_jump(cop)) {
                        int64_t target =
                            (int64_t)cip + 5 +
                            freya_jit_read_i32(callee_chunk, cip + 1);
                        int32_t rel;
                        if (target < 0 ||
                            target > (int64_t)callee_chunk->count) {
                            failed = 1;
                            break;
                        }
                        rel = (int32_t)(offset_map[target] -
                                        (offset_map[cip] + 5));
                        memcpy(bytes + 1, &rel, 4);
                    }
                    if (!builder_emit(&builder, bytes, emit_len,
                                      (uint32_t)callee_index,
                                      (uint32_t)cip)) {
                        failed = 1;
                        break;
                    }
                    cip += clen;
                }
                free(offset_map);
                if (failed) {
                    goto fail;
                }
                if (callee->max_locals > inline_locals) {
                    inline_locals = callee->max_locals;
                }
                if (callee_max_stack > argc &&
                    callee_max_stack - argc > inline_stack_extra) {
                    inline_stack_extra = callee_max_stack - argc;
                }
                inlined_bytes += callee_chunk->count;
                sites++;
                ip += length;
                continue;
            }
        }
        /* Ordinary instruction: copy it, relocating jumps by the
           growth so far. Jump targets in the caller may cross an
           inlined splice; the target's transformed offset is not
           known until it is emitted, so jumps are patched after
           the whole transform using the caller offset map built
           alongside. Simpler and exact: record nothing here and
           fix jumps in the second pass below from the error map,
           which identifies every caller instruction. */
        if (!builder_emit(&builder, chunk->code + ip, length,
                          (uint32_t)function_index, (uint32_t)ip)) {
            goto fail;
        }
        ip += length;
    }
    if (sites == 0) {
        builder_free(&builder);
        free(constants);
        return 0;
    }
    /* Second pass: relocate caller jumps. A caller instruction at
       transformed offset t with error_function == caller and
       error_offset == its original offset; build the map from
       original caller offset to transformed offset by scanning
       instruction boundaries. Inlined regions are skipped by their
       error_function, except the flagged CALL and argument stores,
       which carry the call site's offset: the first of those is
       the call site's transformed position. */
    {
        size_t *caller_map = (size_t *)malloc(
            (chunk->count + 1) * sizeof *caller_map);
        FreyaChunk transformed = {builder.code, NULL, builder.count,
                                  0, NULL, 0, 0};
        size_t t = 0;
        if (caller_map == NULL) {
            goto fail;
        }
        for (ip = 0; ip <= chunk->count; ip++) {
            caller_map[ip] = SIZE_MAX;
        }
        while (t < builder.count) {
            size_t length =
                freya_bytecode_instruction_length(&transformed, t);
            if (builder.error_function[t] == function_index &&
                caller_map[builder.error_offset[t]] == SIZE_MAX) {
                caller_map[builder.error_offset[t]] = t;
            }
            t += length;
        }
        caller_map[chunk->count] = builder.count;
        t = 0;
        while (t < builder.count) {
            FreyaOpcode opcode = (FreyaOpcode)builder.code[t];
            size_t length =
                freya_bytecode_instruction_length(&transformed, t);
            if (builder.error_function[t] == function_index &&
                !builder.inline_check[t] &&
                freya_opcode_is_jump(opcode)) {
                size_t original = builder.error_offset[t];
                int64_t target =
                    (int64_t)original + 5 +
                    freya_jit_read_i32(chunk, original + 1);
                int32_t rel;
                if (target < 0 || target > (int64_t)chunk->count ||
                    caller_map[target] == SIZE_MAX) {
                    free(caller_map);
                    goto fail;
                }
                rel = (int32_t)(caller_map[target] - (t + 5));
                memcpy(builder.code + t + 1, &rel, 4);
            }
            t += length;
        }
        free(caller_map);
    }
    out->chunk.code = builder.code;
    out->chunk.spans = NULL;
    out->chunk.count = builder.count;
    out->chunk.capacity = builder.capacity;
    out->chunk.constants = constants;
    out->chunk.constant_count = constant_count;
    out->chunk.constant_capacity = constant_capacity;
    out->function = *caller;
    out->function.max_locals = caller->max_locals + inline_locals;
    out->function.chunk = out->chunk;
    out->error_function = builder.error_function;
    out->error_offset = builder.error_offset;
    out->inline_check = builder.inline_check;
    out->max_stack = caller_max_stack + inline_stack_extra;
    return 1;
fail:
    builder_free(&builder);
    free(constants);
    return 0;
}
