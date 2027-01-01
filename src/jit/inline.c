#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Small-callee inlining for both JIT paths, done as a bytecode
   transform before either emitter runs, so both architectures
   and both paths share one implementation and one set of rules.

   A call site is inlined when the callee is eligible on the
   caller's path (scalar callees only into scalar callers; a
   scalar or general leaf into a general caller), is a leaf (its
   chunk contains no call-like opcode, so inlining cannot
   recurse or nest), and is small. The callee chunk is spliced
   into the caller chunk with its locals remapped into an inline
   area after the caller's locals (shared by every site, since a
   leaf body cannot re-enter), its constants appended, its jumps
   relocated, and each RETURN rewritten as a jump to the splice
   exit, leaving the result on the operand stack exactly where a
   call would. On the general path the exit also releases every
   callee local: the compiler's own scope releases already ran,
   so each is a void-slot check, and no owned value can linger
   in the inline area between calls even on a path the compiler
   left unreleased. The result is a separately retained value,
   so releasing a local it aliases cannot free it.

   Three things must not change observably. The recursion depth
   limit: the original CALL instruction stays in the transformed
   chunk flagged in inline_check, and the emitters emit only the
   finalizer drain (general path) and the depth check for it.
   Diagnostics: error_function/error_offset map every
   transformed offset back to the function and bytecode offset
   it came from, so an error inside an inlined body is reported
   in the callee at the callee's own span, and the depth check
   is reported at the call site in the caller; helper calls from
   an inlined general body attribute their span and chunk
   operands to the callee through the frame (see vm.h). Entry:
   a general caller's resume dispatch maps each original loop
   head through entry_map, so on-stack replacement enters the
   transformed chunk at the same instruction with the inline
   area zeroed below the operand stack.

   A small leaf method call splices the same way on the
   general path: the receiver is argument zero, and the
   splice exit moves self back to the caller's writeback
   slot before releasing the callee locals, exactly as the
   RETURN handler does. The move is TAKE_LOCAL plus the
   ordinary store: a plain self slot transfers its
   allocation with no retain copy and no self release,
   while a self slot shared through a capture or
   reference cell retains a copy of the pointee and keeps
   the cell for the local releases, so closures and
   aliases sharing that place keep reading it. A known small leaf closure call
   splices the same way on the general path, behind a
   guard on the closure value
   itself. Provenance (which MAKE_CLOSURE a local was last
   stored from, tracked in program order, and which closure
   a direct callee returns, resolved through factory
   functions and closures returning closures) only names
   the candidate callee; the flagged CALL_VALUE the emitters
   see checks at run time that the closure operand really is
   that function with that capture count, binds the
   arguments and the retained captures into the inline
   locals, and releases the closure operand, exactly as a
   frame entry would. Any other closure value - rebound,
   aliased through a cell, a generator or async function -
   takes the shared CALL_VALUE helper with the operand stack
   untouched, so provenance can be wrong without ever being
   unsound. Capture mutation, aliasing, and rebinding are
   the frame's own: the inline capture slots hold the same
   retained cell or reference the closure environment holds.

   The one deliberate difference is accounting: an inlined call
   does not increment the JIT call counter, because no call
   happens. */

/* A match over a few enumeration variants compiles past
   100 bytecode bytes, so the callee budget covers that
   canonical small dispatch; the total spliced-byte budget
   per caller below bounds caller growth unchanged. */
#define FREYA_JIT_INLINE_MAX_CALLEE_BYTES 192
#define FREYA_JIT_INLINE_MAX_CALLEE_LOCALS 16
#define FREYA_JIT_INLINE_MAX_TOTAL_BYTES 2048
#define FREYA_JIT_INLINE_MAX_CAPTURES 16

typedef struct {
    uint8_t *code;
    size_t count;
    size_t capacity;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
    int32_t *depths;
    FreyaJitInlineSite *sites;
} Builder;

static int builder_reserve(Builder *builder, size_t extra) {
    size_t needed = builder->count + extra;
    size_t capacity;
    uint8_t *code;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
    int32_t *depths;
    FreyaJitInlineSite *sites;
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
    depths = (int32_t *)realloc(builder->depths,
                                capacity * sizeof *depths);
    sites = (FreyaJitInlineSite *)realloc(
        builder->sites, capacity * sizeof *sites);
    if (code == NULL || error_function == NULL ||
        error_offset == NULL || inline_check == NULL ||
        depths == NULL || sites == NULL) {
        /* Keep whichever allocations succeeded so the caller can
           free them all through the builder. */
        if (code != NULL) builder->code = code;
        if (error_function != NULL)
            builder->error_function = error_function;
        if (error_offset != NULL)
            builder->error_offset = error_offset;
        if (inline_check != NULL)
            builder->inline_check = inline_check;
        if (depths != NULL) builder->depths = depths;
        if (sites != NULL) builder->sites = sites;
        return 0;
    }
    builder->code = code;
    builder->error_function = error_function;
    builder->error_offset = error_offset;
    builder->inline_check = inline_check;
    builder->depths = depths;
    builder->sites = sites;
    builder->capacity = capacity;
    return 1;
}

static int builder_emit(Builder *builder, const uint8_t *bytes,
                        size_t count, uint32_t function,
                        uint32_t offset, int32_t depth) {
    size_t i;
    if (!builder_reserve(builder, count)) {
        return 0;
    }
    memcpy(builder->code + builder->count, bytes, count);
    for (i = 0; i < count; i++) {
        builder->error_function[builder->count + i] = function;
        builder->error_offset[builder->count + i] = offset;
        builder->inline_check[builder->count + i] = 0;
        builder->depths[builder->count + i] = depth;
        builder->sites[builder->count + i].candidate = -1;
        builder->sites[builder->count + i].captures = 0;
        builder->sites[builder->count + i].base = 0;
        builder->sites[builder->count + i].end_offset = 0;
    }
    builder->count += count;
    return 1;
}

static void builder_free(Builder *builder) {
    free(builder->code);
    free(builder->error_function);
    free(builder->error_offset);
    free(builder->inline_check);
    free(builder->depths);
    free(builder->sites);
    memset(builder, 0, sizeof *builder);
}

/* Call-like and frame-identity opcodes a general leaf must not
   contain: anything that enters another function, suspends, or
   packages the callee's own locals for later execution. Every
   other opcode the general path emits is spliced exactly: its
   helper, when it has one, resolves spans and chunk operands in
   the callee through the frame attribution. */
static int general_leaf_opcode(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_CALL:
    case FREYA_OPCODE_CALL_METHOD:
    case FREYA_OPCODE_CALL_VALUE:
    case FREYA_OPCODE_CALL_CORE_METHOD:
    case FREYA_OPCODE_CALL_DYNAMIC:
    case FREYA_OPCODE_CALL_BUILTIN:
    case FREYA_OPCODE_CALL_STD:
    case FREYA_OPCODE_MAKE_CLOSURE:
    case FREYA_OPCODE_MAKE_ITERATOR:
    case FREYA_OPCODE_ITER_NEXT:
    case FREYA_OPCODE_YIELD:
    case FREYA_OPCODE_AWAIT:
        return 0;
    default:
        return 1;
    }
}

/* Whether the callee may be inlined, its proven operand-stack
   bound when it may, and (general form) its proven depth at
   every bytecode offset, which the caller frees. */
static int callee_inlinable(const FreyaCompiledProgram *program,
                            size_t caller_index, size_t callee_index,
                            uint16_t argc, int general,
                            int allow_captures,
                            size_t *max_stack_out,
                            int32_t **depths_out) {
    const FreyaCompiledFunction *callee;
    FreyaJitKind kind = FREYA_JIT_NONE;
    size_t max_stack = 0;
    size_t ip = 0;
    int32_t *depths;
    int ok;
    *depths_out = NULL;
    if (callee_index == caller_index ||
        callee_index >= program->function_count) {
        return 0;
    }
    callee = &program->functions[callee_index];
    /* noinline() is honored unconditionally; inline() raises
       the size and locals budgets fourfold. Both remain
       hints within the leaf rules below: a callee that calls
       anything still cannot be spliced. */
    if (callee->inline_hint < 0) {
        return 0;
    }
    if (callee->is_generator || callee->is_async ||
        callee->is_foreign || callee->is_native ||
        callee->arity != argc ||
        (callee->capture_count != 0 && !allow_captures) ||
        callee->capture_count > FREYA_JIT_INLINE_MAX_CAPTURES ||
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
        FreyaOpcode opcode = (FreyaOpcode)callee->chunk.code[ip];
        if (length == 0 ||
            (general ? !general_leaf_opcode(opcode)
                     : opcode == FREYA_OPCODE_CALL || length > 5)) {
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
    if (!ok || kind == FREYA_JIT_NONE ||
        (!general && kind != FREYA_JIT_SCALAR)) {
        free(depths);
        return 0;
    }
    *max_stack_out = max_stack;
    if (general) {
        *depths_out = depths;
    } else {
        free(depths);
    }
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
    free(inlined->depths);
    free(inlined->entry_map);
    free(inlined->constant_ptrs);
    free(inlined->sites);
    memset(inlined, 0, sizeof *inlined);
}

/* Closure provenance for candidate naming. Program-order
   provenance: a local remembers the function index of the
   MAKE_CLOSURE value last stored into it, and the operand
   stack simulation carries that index through loads and
   stores. Provenance also flows through call results: a
   direct callee whose RETURN carries a known closure - a
   factory function, transitively through factories
   returning factories - names the candidate for the call
   result, and a known closure whose body returns a closure
   does the same for its CALL_VALUE result. Control flow
   joins, rebinding through a captured cell, a conditional
   factory returning a different closure than the candidate,
   and every other way the actual closure can differ from
   the candidate are exactly what the run-time guard at the
   splice site checks, so this scan only has to be right
   often enough to name the hot closure; a wrong candidate
   is a guard miss on the shared path, never a wrong body.
   A closure that arrives as a parameter, out of a
   container, or through a dynamic or builtin call has no
   provenance and keeps the shared path. A call result
   travels through the simulation unresolved, encoded as
   -(callee + 2), and resolves only where a candidate is
   actually named - a CALL_VALUE operand or a RETURN - so
   compiling a caller never analyzes callees whose results
   are not called as closures. */
typedef struct {
    const FreyaCompiledProgram *program;
    /* Per function: the closure its RETURN carries, or -1. */
    int32_t *return_candidate;
    /* Per function: 0 unknown, 1 resolving, 2 resolved. The
       resolving mark makes recursive factories terminate;
       the nesting cap bounds the C stack on a long factory
       chain, at the price of a lost candidate. */
    uint8_t *resolved;
} Provenance;

#define FREYA_JIT_PROVENANCE_MAX_NESTING 64

static int32_t provenance_scan(Provenance *provenance,
                               size_t function_index,
                               size_t max_stack,
                               const int32_t *depths,
                               int32_t *candidates,
                               unsigned nesting);
static int32_t provenance_return(Provenance *provenance,
                                 size_t function_index,
                                 unsigned nesting) {
    const FreyaCompiledFunction *function;
    FreyaJitKind kind = FREYA_JIT_NONE;
    size_t max_stack = 0;
    int32_t *depths;
    int32_t candidate = -1;
    if (function_index >= provenance->program->function_count ||
        nesting > FREYA_JIT_PROVENANCE_MAX_NESTING) {
        return -1;
    }
    if (provenance->resolved[function_index] != 0) {
        return provenance->return_candidate[function_index];
    }
    provenance->resolved[function_index] = 1;
    function = &provenance->program->functions[function_index];
    /* A generator or async call packages an Iterator or a
       Future, never the closure itself; a foreign or native
       callee has no chunk to scan. */
    if (!function->is_generator && !function->is_async &&
        !function->is_foreign && !function->is_native &&
        function->chunk.count > 0) {
        depths = (int32_t *)malloc(function->chunk.count *
                                   sizeof *depths);
        if (depths != NULL) {
            if (freya_jit_analyze(provenance->program,
                                  function_index, &kind,
                                  &max_stack, depths) &&
                kind != FREYA_JIT_NONE) {
                candidate = provenance_scan(
                    provenance, function_index, max_stack, depths,
                    NULL, nesting);
            }
            free(depths);
        }
    }
    provenance->return_candidate[function_index] = candidate;
    provenance->resolved[function_index] = 2;
    return candidate;
}

/* Resolves one simulation entry to a closure candidate:
   a MAKE_CLOSURE index names itself, an encoded call
   result resolves through the callee's RETURN, and -1
   stays -1. */
static int32_t provenance_resolve(Provenance *provenance,
                                  int32_t entry,
                                  unsigned nesting) {
    if (entry >= 0) {
        return entry;
    }
    if (entry <= -2) {
        return provenance_return(provenance,
                                 (size_t)(-entry - 2),
                                 nesting + 1);
    }
    return -1;
}

/* One provenance simulation over a function chunk. When
   candidates is non-NULL it receives the candidate closure
   callee per CALL_VALUE offset, or -1. Returns the closure
   a RETURN in the chunk carries, or -1: the first RETURN
   with provenance names it, because a later RETURN of a
   different closure is a guard miss, not a hazard, and the
   implicit void return at the chunk end carries none. */
static int32_t provenance_scan(Provenance *provenance,
                               size_t function_index,
                               size_t max_stack,
                               const int32_t *depths,
                               int32_t *candidates,
                               unsigned nesting) {
    const FreyaCompiledFunction *function =
        &provenance->program->functions[function_index];
    const FreyaChunk *chunk = &function->chunk;
    int32_t *slot_map;
    int32_t *prov;
    size_t prov_capacity = max_stack + 1;
    size_t prov_count = 0;
    size_t ip = 0;
    size_t i;
    int32_t return_candidate = -1;
    slot_map = (int32_t *)malloc(
        (function->max_locals == 0 ? 1 : function->max_locals) *
        sizeof *slot_map);
    prov = (int32_t *)malloc(prov_capacity * sizeof *prov);
    if (slot_map == NULL || prov == NULL) {
        free(slot_map);
        free(prov);
        return -1;
    }
    for (i = 0; i < function->max_locals; i++) {
        slot_map[i] = -1;
    }
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length =
            freya_bytecode_instruction_length(chunk, ip);
        int32_t depth = depths[ip];
        long pops = -1;
        long pushes = 0;
        int32_t pushed = -1;
        if (length == 0) {
            break;
        }
        if (depth < 0) {
            ip += length;
            continue;
        }
        /* Resynchronize with the proven depth: a jump target
           can arrive with a different stack than the
           fallthrough simulation left. */
        if (prov_count > (size_t)depth) {
            prov_count = (size_t)depth;
        }
        while (prov_count < (size_t)depth &&
               prov_count < prov_capacity) {
            prov[prov_count++] = -1;
        }
        switch (opcode) {
        case FREYA_OPCODE_LOAD_LOCAL:
        case FREYA_OPCODE_LOAD_RAW_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            pops = 0;
            pushes = 1;
            pushed = slot < function->max_locals
                         ? slot_map[slot]
                         : -1;
            break;
        }
        case FREYA_OPCODE_MAKE_CLOSURE:
            pops = freya_jit_read_u16(chunk, ip + 3);
            pushes = 1;
            pushed = freya_jit_read_u16(chunk, ip + 1);
            break;
        case FREYA_OPCODE_STORE_LOCAL:
        case FREYA_OPCODE_STORE_RAW_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            if (slot < function->max_locals) {
                slot_map[slot] =
                    prov_count > 0 ? prov[prov_count - 1] : -1;
            }
            pops = 1;
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL:
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_jit_read_u16(chunk, ip + 1);
            if (slot < function->max_locals) {
                slot_map[slot] = -1;
            }
            pops = 0;
            break;
        }
        case FREYA_OPCODE_CALL:
        case FREYA_OPCODE_CALL_METHOD:
            pops = freya_jit_read_u16(chunk, ip + 3);
            pushes = 1;
            pushed = -(int32_t)freya_jit_read_u16(chunk, ip + 1) -
                     2;
            break;
        case FREYA_OPCODE_CALL_VALUE: {
            uint16_t argc = freya_jit_read_u16(chunk, ip + 1);
            int32_t entry =
                depth > argc ? prov[depth - argc - 1] : -1;
            int32_t candidate = provenance_resolve(
                provenance, entry, nesting);
            if (candidates != NULL) {
                candidates[ip] = candidate;
            }
            pops = (long)argc + 1;
            pushes = 1;
            pushed = candidate >= 0 ? -candidate - 2 : -1;
            break;
        }
        case FREYA_OPCODE_CALL_CORE_METHOD: {
            uint16_t writeback =
                freya_jit_read_u16(chunk, ip + 5);
            if (writeback != 0xFFFFu &&
                writeback < function->max_locals) {
                slot_map[writeback] = -1;
            }
            pops = freya_jit_read_u16(chunk, ip + 3);
            pushes = 1;
            break;
        }
        case FREYA_OPCODE_CALL_BUILTIN:
            pops = chunk->code[ip + 2];
            pushes = 1;
            break;
        case FREYA_OPCODE_CALL_STD:
            pops = chunk->code[ip + 2];
            pushes = 1;
            break;
        case FREYA_OPCODE_CALL_DYNAMIC:
            pops = (long)freya_jit_read_u16(chunk, ip + 3) + 1;
            pushes = 1;
            break;
        case FREYA_OPCODE_JUMP:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
            pops = 0;
            break;
        case FREYA_OPCODE_JUMP_IF_FALSE:
            pops = 1;
            break;
        case FREYA_OPCODE_RETURN:
            if (return_candidate < 0 && depth > 0 &&
                prov_count >= (size_t)depth) {
                return_candidate = provenance_resolve(
                    provenance, prov[depth - 1], nesting);
            }
            pops = 0;
            break;
        default:
            break;
        }
        if (pops < 0) {
            /* Generic stack effect from the proven depths of
               this instruction and its fallthrough successor.
               A stale provenance entry can survive below a
               result this way; the guard makes that a miss,
               not a hazard. */
            if (ip + length < chunk->count &&
                depths[ip + length] >= 0) {
                long delta =
                    (long)depths[ip + length] - depth;
                if (delta > 0) {
                    pops = 0;
                    pushes = delta;
                } else {
                    pops = -delta;
                    pushes = 0;
                }
            } else {
                pops = 0;
            }
        }
        while (pops-- > 0 && prov_count > 0) {
            prov_count--;
        }
        while (pushes-- > 0 && prov_count < prov_capacity) {
            prov[prov_count++] = pushed;
            pushed = -1;
        }
        ip += length;
    }
    free(slot_map);
    free(prov);
    return return_candidate;
}

/* Candidate closure callee per CALL_VALUE offset in the
   caller, or -1. Returns NULL when no candidate is
   available. */
static int32_t *closure_candidates(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths) {
    const FreyaChunk *chunk =
        &program->functions[function_index].chunk;
    Provenance provenance;
    int32_t *candidates;
    size_t i;
    if (caller_depths == NULL || chunk->count == 0) {
        return NULL;
    }
    candidates =
        (int32_t *)malloc(chunk->count * sizeof *candidates);
    provenance.program = program;
    provenance.return_candidate = (int32_t *)malloc(
        (program->function_count == 0 ? 1
                                      : program->function_count) *
        sizeof *provenance.return_candidate);
    provenance.resolved = (uint8_t *)calloc(
        program->function_count == 0 ? 1
                                     : program->function_count,
        sizeof *provenance.resolved);
    if (candidates == NULL ||
        provenance.return_candidate == NULL ||
        provenance.resolved == NULL) {
        free(candidates);
        free(provenance.return_candidate);
        free(provenance.resolved);
        return NULL;
    }
    for (i = 0; i < chunk->count; i++) {
        candidates[i] = -1;
    }
    for (i = 0; i < program->function_count; i++) {
        provenance.return_candidate[i] = -1;
    }
    (void)provenance_scan(&provenance, function_index,
                          caller_max_stack, caller_depths,
                          candidates, 0);
    free(provenance.return_candidate);
    free(provenance.resolved);
    return candidates;
}

static int inline_callees(const FreyaCompiledProgram *program,
                          size_t function_index,
                          size_t caller_max_stack, int general,
                          const int32_t *caller_depths,
                          FreyaJitInlined *out) {
    const FreyaCompiledFunction *caller =
        &program->functions[function_index];
    const FreyaChunk *chunk = &caller->chunk;
    Builder builder;
    FreyaValue *constants = NULL;
    const FreyaValue **constant_ptrs = NULL;
    size_t constant_count = 0;
    size_t constant_capacity = 0;
    size_t inline_locals = 0;
    size_t inline_stack_extra = 0;
    size_t inlined_bytes = 0;
    size_t sites = 0;
    size_t ip = 0;
    int32_t *candidates = NULL;
    memset(out, 0, sizeof *out);
    memset(&builder, 0, sizeof builder);
    /* Constants start as the caller's; each inlined callee's are
       appended (per site, which is bounded by the byte budget). */
    constant_capacity = chunk->constant_count + 16;
    constants = (FreyaValue *)malloc(constant_capacity *
                                     sizeof *constants);
    constant_ptrs = (const FreyaValue **)malloc(
        constant_capacity * sizeof *constant_ptrs);
    if (constants == NULL || constant_ptrs == NULL) {
        free(constants);
        free(constant_ptrs);
        return 0;
    }
    if (chunk->constant_count > 0) {
        size_t i;
        memcpy(constants, chunk->constants,
               chunk->constant_count * sizeof *constants);
        for (i = 0; i < chunk->constant_count; i++) {
            constant_ptrs[i] = &chunk->constants[i];
        }
    }
    constant_count = chunk->constant_count;
    if (general) {
        candidates = closure_candidates(program, function_index,
                                        caller_max_stack,
                                        caller_depths);
    }

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        int32_t depth =
            caller_depths != NULL ? caller_depths[ip] : -1;
        if ((opcode == FREYA_OPCODE_CALL ||
             (opcode == FREYA_OPCODE_CALL_METHOD && general) ||
             (opcode == FREYA_OPCODE_CALL_VALUE && general &&
              candidates != NULL && candidates[ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 1))) &&
            ip + length < chunk->count &&
            inlined_bytes < FREYA_JIT_INLINE_MAX_TOTAL_BYTES) {
            int is_closure =
                opcode == FREYA_OPCODE_CALL_VALUE;
            uint16_t callee_index =
                is_closure
                    ? (uint16_t)candidates[ip]
                    : freya_jit_read_u16(chunk, ip + 1);
            uint16_t argc = freya_jit_read_u16(
                chunk, ip + (is_closure ? 1 : 3));
            size_t callee_max_stack = 0;
            int32_t *callee_depths = NULL;
            if (callee_inlinable(program, function_index,
                                 callee_index, argc, general,
                                 is_closure, &callee_max_stack,
                                 &callee_depths)) {
                const FreyaCompiledFunction *callee =
                    &program->functions[callee_index];
                const FreyaChunk *callee_chunk = &callee->chunk;
                size_t base = caller->max_locals;
                size_t const_base = constant_count;
                size_t splice_start;
                size_t exit_start;
                size_t *offset_map;
                size_t cip;
                size_t i;
                int failed = 0;
                /* Operand depth below the arguments (and
                   below the closure operand at a closure
                   site): the depth every spliced instruction
                   is offset by. */
                int32_t stack_base =
                    depth < 0
                        ? -1
                        : depth - (int32_t)argc -
                              (is_closure ? 1 : 0);
                size_t flagged_offset = 0;
                /* Method writeback slot in the caller, or
                   0xFFFF when self does not copy back. */
                uint16_t writeback =
                    opcode == FREYA_OPCODE_CALL_METHOD
                        ? freya_jit_read_u16(chunk, ip + 5)
                        : 0xFFFFu;
                /* Append the callee constants. */
                if (constant_count + callee_chunk->constant_count >
                    constant_capacity) {
                    size_t capacity = constant_capacity * 2 +
                                      callee_chunk->constant_count;
                    FreyaValue *grown = (FreyaValue *)realloc(
                        constants, capacity * sizeof *grown);
                    const FreyaValue **grown_ptrs =
                        (const FreyaValue **)realloc(
                            constant_ptrs,
                            capacity * sizeof *grown_ptrs);
                    if (grown != NULL) {
                        constants = grown;
                    }
                    if (grown_ptrs != NULL) {
                        constant_ptrs = grown_ptrs;
                    }
                    if (grown == NULL || grown_ptrs == NULL) {
                        free(callee_depths);
                        goto fail;
                    }
                    constant_capacity = capacity;
                }
                if (callee_chunk->constant_count > 0) {
                    size_t ci;
                    memcpy(constants + constant_count,
                           callee_chunk->constants,
                           callee_chunk->constant_count *
                               sizeof *constants);
                    for (ci = 0; ci < callee_chunk->constant_count;
                         ci++) {
                        constant_ptrs[constant_count + ci] =
                            &callee_chunk->constants[ci];
                    }
                }
                constant_count += callee_chunk->constant_count;
                if (const_base + callee_chunk->constant_count >
                    65536) {
                    free(callee_depths);
                    goto fail;
                }
                offset_map = (size_t *)malloc(
                    (callee_chunk->count + 1) * sizeof *offset_map);
                if (offset_map == NULL) {
                    free(callee_depths);
                    goto fail;
                }
                /* The flagged call: drain and depth check
                   only at a direct site; at a closure site
                   the guard, argument and capture binding,
                   and closure release as well, with the
                   shared helper on a guard miss. */
                flagged_offset = builder.count;
                if (!builder_emit(&builder, chunk->code + ip, length,
                                  (uint32_t)function_index,
                                  (uint32_t)ip, depth)) {
                    free(offset_map);
                    free(callee_depths);
                    goto fail;
                }
                builder.inline_check[flagged_offset] =
                    is_closure ? 2 : 1;
                if (is_closure) {
                    builder.sites[flagged_offset].candidate =
                        callee_index;
                    builder.sites[flagged_offset].captures =
                        (uint32_t)callee->capture_count;
                    builder.sites[flagged_offset].base =
                        (uint32_t)base;
                }
                /* Store arguments into the inline locals, top of
                   stack last argument first. The inline slots
                   are void here (fresh frame, or released at
                   the previous splice exit), so the ordinary
                   store cannot write through a stale reference
                   cell. */
                for (i = is_closure ? 0 : argc; i-- > 0;) {
                    uint8_t store[3];
                    uint16_t slot = (uint16_t)(base + i);
                    store[0] = (uint8_t)FREYA_OPCODE_STORE_LOCAL;
                    store[1] = (uint8_t)(slot & 0xff);
                    store[2] = (uint8_t)(slot >> 8);
                    if (!builder_emit(
                            &builder, store, 3,
                            (uint32_t)function_index, (uint32_t)ip,
                            stack_base < 0
                                ? -1
                                : stack_base + (int32_t)i + 1)) {
                        failed = 1;
                        break;
                    }
                }
                /* Zero the remaining callee locals, as a fresh
                   frame would. At a closure site the flagged
                   instruction already bound the arguments and
                   captures, so zeroing starts past them. */
                for (i = callee->arity +
                         (is_closure ? callee->capture_count : 0);
                     !failed && i < callee->max_locals; i++) {
                    uint8_t zero[4];
                    uint16_t slot = (uint16_t)(base + i);
                    zero[0] = (uint8_t)FREYA_OPCODE_VOID;
                    zero[1] = (uint8_t)FREYA_OPCODE_STORE_LOCAL;
                    zero[2] = (uint8_t)(slot & 0xff);
                    zero[3] = (uint8_t)(slot >> 8);
                    if (!builder_emit(&builder, zero, 1,
                                      (uint32_t)function_index,
                                      (uint32_t)ip, stack_base) ||
                        !builder_emit(
                            &builder, zero + 1, 3,
                            (uint32_t)function_index, (uint32_t)ip,
                            stack_base < 0 ? -1 : stack_base + 1)) {
                        failed = 1;
                    }
                }
                splice_start = builder.count;
                /* Map callee offsets to transformed offsets;
                   RETURN (1 byte) becomes JUMP (5 bytes) to the
                   splice exit. */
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
                    exit_start = at;
                }
                cip = 0;
                while (!failed && cip < callee_chunk->count) {
                    FreyaOpcode cop =
                        (FreyaOpcode)callee_chunk->code[cip];
                    size_t clen = freya_bytecode_instruction_length(
                        callee_chunk, cip);
                    size_t emit_len = clen;
                    uint8_t *bytes = (uint8_t *)malloc(
                        clen > 5 ? clen : 5);
                    int32_t body_depth =
                        stack_base < 0 || callee_depths == NULL ||
                                callee_depths[cip] < 0
                            ? -1
                            : stack_base + callee_depths[cip];
                    if (bytes == NULL) {
                        failed = 1;
                        break;
                    }
                    memcpy(bytes, callee_chunk->code + cip, clen);
                    if (cop == FREYA_OPCODE_RETURN) {
                        int32_t rel = (int32_t)(
                            exit_start - (offset_map[cip] + 5));
                        bytes[0] = (uint8_t)FREYA_OPCODE_JUMP;
                        memcpy(bytes + 1, &rel, 4);
                        emit_len = 5;
                    } else if (cop == FREYA_OPCODE_LOAD_LOCAL ||
                               cop == FREYA_OPCODE_TAKE_LOCAL ||
                               cop == FREYA_OPCODE_LOAD_RAW_LOCAL ||
                               cop == FREYA_OPCODE_STORE_LOCAL ||
                               cop == FREYA_OPCODE_STORE_RAW_LOCAL ||
                               cop == FREYA_OPCODE_RELEASE_LOCAL ||
                               cop == FREYA_OPCODE_INC_LOCAL ||
                               cop == FREYA_OPCODE_STORE_PATH ||
                               cop == FREYA_OPCODE_STORE_PATH_RAW ||
                               cop == FREYA_OPCODE_LOAD_PATH ||
                               cop == FREYA_OPCODE_TAKE_PATH ||
                               cop == FREYA_OPCODE_ENUM_TAG_PATH ||
                               cop == FREYA_OPCODE_LOAD_REFERENCE_PATH) {
                        /* Local slot, or path root slot: both
                           name a callee local at operand one. */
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
                    } else if (cop == FREYA_OPCODE_BUILD_STRING) {
                        /* Literal indexes name callee constants,
                           like CONST: relocate each into the merged
                           pool. Width/precision pairs follow and
                           carry no indexes. */
                        uint16_t count =
                            freya_jit_read_u16(callee_chunk, cip + 1);
                        size_t lit;
                        for (lit = 0; lit <= (size_t)count; lit++) {
                            uint16_t index = (uint16_t)(
                                const_base +
                                freya_jit_read_u16(
                                    callee_chunk,
                                    cip + 3 + lit * 2));
                            bytes[3 + lit * 2] =
                                (uint8_t)(index & 0xff);
                            bytes[4 + lit * 2] =
                                (uint8_t)(index >> 8);
                        }
                    } else if (freya_opcode_is_jump(cop)) {
                        int64_t target =
                            (int64_t)cip + 5 +
                            freya_jit_read_i32(callee_chunk, cip + 1);
                        int32_t rel;
                        if (target < 0 ||
                            target > (int64_t)callee_chunk->count) {
                            free(bytes);
                            failed = 1;
                            break;
                        }
                        rel = (int32_t)(offset_map[target] -
                                        (offset_map[cip] + 5));
                        memcpy(bytes + 1, &rel, 4);
                    }
                    if (!builder_emit(&builder, bytes, emit_len,
                                      (uint32_t)callee_index,
                                      (uint32_t)cip, body_depth)) {
                        failed = 1;
                    }
                    free(bytes);
                    cip += clen;
                }
                free(offset_map);
                free(callee_depths);
                if (failed) {
                    goto fail;
                }
                /* Splice exit (general path): move self back
                   for a method writeback, then release every
                   callee local, leaving the result on the
                   stack. Scalar locals own nothing.
                   TAKE_LOCAL transfers a plain self slot
                   with no retain copy, leaving void for the
                   release below, and retains a copy of the
                   pointee when self is shared through a
                   capture or reference cell, leaving that
                   cell for the release. The store writes
                   through a cell or reference in the caller
                   slot and releases the old receiver before
                   the callee locals release, exactly as the
                   RETURN handler orders it. The result is a
                   separately retained value, so moving self
                   cannot free a result that aliases it. */
                if (general && writeback != 0xFFFFu &&
                    callee->arity > 0) {
                    uint8_t load[3];
                    uint8_t store[3];
                    load[0] = (uint8_t)FREYA_OPCODE_TAKE_LOCAL;
                    load[1] = (uint8_t)(base & 0xff);
                    load[2] = (uint8_t)(base >> 8);
                    store[0] = (uint8_t)FREYA_OPCODE_STORE_LOCAL;
                    store[1] = (uint8_t)(writeback & 0xff);
                    store[2] = (uint8_t)(writeback >> 8);
                    if (!builder_emit(
                            &builder, load, 3,
                            (uint32_t)function_index, (uint32_t)ip,
                            stack_base < 0 ? -1
                                           : stack_base + 1) ||
                        !builder_emit(
                            &builder, store, 3,
                            (uint32_t)function_index, (uint32_t)ip,
                            stack_base < 0 ? -1
                                           : stack_base + 2)) {
                        goto fail;
                    }
                }
                if (general) {
                    /* Newest local first, as the compiler's
                       own scope releases run. */
                    i = callee->max_locals;
                    while (i > 0) {
                        uint8_t release[3];
                        uint16_t slot;
                        i--;
                        slot = (uint16_t)(base + i);
                        release[0] =
                            (uint8_t)FREYA_OPCODE_RELEASE_LOCAL;
                        release[1] = (uint8_t)(slot & 0xff);
                        release[2] = (uint8_t)(slot >> 8);
                        if (!builder_emit(
                                &builder, release, 3,
                                (uint32_t)callee_index,
                                (uint32_t)(callee_chunk->count - 1),
                                stack_base < 0 ? -1
                                               : stack_base + 1)) {
                            goto fail;
                        }
                    }
                }
                if (is_closure) {
                    builder.sites[flagged_offset].end_offset =
                        (uint32_t)builder.count;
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
                          (uint32_t)function_index, (uint32_t)ip,
                          depth)) {
            goto fail;
        }
        ip += length;
    }
    free(candidates);
    candidates = NULL;
    if (sites == 0) {
        builder_free(&builder);
        free(constants);
        free(constant_ptrs);
        return 0;
    }
    /* Second pass: relocate caller jumps. A caller instruction at
       transformed offset t with error_function == caller and
       error_offset == its original offset; build the map from
       original caller offset to transformed offset by scanning
       instruction boundaries. Inlined regions are skipped by their
       error_function, except the flagged CALL and argument stores,
       which carry the call site's offset: the first of those is
       the call site's transformed position. The map is also the
       entry map the general resume dispatch uses. */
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
        out->entry_map = general ? caller_map : NULL;
        if (!general) {
            free(caller_map);
        }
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
    out->depths = general ? builder.depths : NULL;
    out->constant_ptrs = general ? constant_ptrs : NULL;
    out->sites = general ? builder.sites : NULL;
    if (!general) {
        free(builder.depths);
        free(constant_ptrs);
        free(builder.sites);
    }
    out->max_stack = caller_max_stack + inline_stack_extra;
    return 1;
fail:
    free(candidates);
    builder_free(&builder);
    free(constants);
    free(constant_ptrs);
    return 0;
}

int freya_jit_inline_small_callees(const FreyaCompiledProgram *program,
                                   size_t function_index,
                                   size_t caller_max_stack,
                                   FreyaJitInlined *out) {
    return inline_callees(program, function_index, caller_max_stack,
                          0, NULL, out);
}

int freya_jit_inline_general_callees(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths,
    FreyaJitInlined *out) {
    return inline_callees(program, function_index, caller_max_stack,
                          1, caller_depths, out);
}
