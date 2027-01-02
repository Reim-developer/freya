#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Small-callee inlining for both JIT paths, as a bytecode transform
   before either emitter runs. A call site splices when the callee is
   eligible on the caller path (scalar callees only into scalar
   callers; a scalar or general leaf into a general caller) and small;
   general callees calling only direct, method, closure, and dynamic
   callees splice recursively to the nesting cap, direct and method
   cycles never splice, and a work budget bounds compile time. The body
   splices in with locals remapped to a shared inline area after the
   caller locals, constants appended, jumps relocated, and RETURN
   rewritten as a jump to the exit; the general-path exit releases
   every body local, and the result is separately retained. The
   original CALL stays flagged in inline_check for the depth check,
   error_function/error_offset map transformed offsets back to the
   callee, and entry_map maps loop heads for on-stack replacement.
   Method splices move self back to the writeback slot before releasing
   callee locals. A body creating a closure splices like any other:
   the capture values are on the operand stack and closure creation
   names no frame, so a factory call pays no frame per created
   closure. Closure and dynamic splices run behind runtime
   guards; provenance (provenance.c) only names candidates, and a guard
   miss takes the next candidate or the shared helper with the operand
   stack untouched. A mutable-self dynamic splice with a narrow-leaf
   body borrows the concrete self under the dynamic_borrow_leaf proof.
   A Maybe or Result map or and_then core method rewrites in the
   same transform: the flagged entry (inline_check 10) falls through
   only with no finalizer queued, no sort comparator guard active,
   an enumeration receiver, and a function callback, and every other
   shape takes the shared core-method helper with the operands
   untouched. The generated sequence stores receiver and callback in
   two scratch inline locals, branches on the borrowed variant tag
   (zero present, nonzero absent), calls the callback on the
   retained payload through the guarded closure splice binding past
   the scratch pair (or the shared CALL_VALUE helper when no
   candidate splices), wraps a map result in variant zero, returns
   an and_then result bare, builds the absent value without calling
   the callback, releases receiver before callback, and drains
   queued finalizers at the join (inline_check 11). The tag and
   payload path walks root at the scratch receiver the entry proved
   an enumeration and no generated instruction or callback local can
   mutate, so their helper fallback is unreachable. An absent
   receiver makes no call and takes no depth check; a present one
   takes the generated call guard, depth check, and helper at the
   core-method span. A callee whose only core methods are
   this shape splices as its own transform, an unrewritten site
   keeping the shared helper, sound with no writeback slot. A body
   carrying DEFER splices like any other synchronous body: the
   DEFER_PUSH watermark rebases into the inline locals and the
   flagged push (inline_check 12) names the segment bound, so the
   shared defer record releases exactly the segment locals the
   callee frame would have released, before its cleanup, at the
   matching DEFER_RUN and on the frame error unwind alike; the
   splice counts in the shared depth while it runs, because the
   cleanup call enters at the callee depth. A cleanup
   registration in a synchronous chain whose synthesized
   lambda captures at most FREYA_DEFER_INLINE_CAPTURES
   values registers with its captures inline in the defer
   record: the flagged MAKE_CLOSURE writes the record
   directly and the DEFER_PUSH after it emits nothing, so
   no closure allocates and no helper registers it; a
   queued finalizer or a full record array takes the
   shared registration helper, which drains and grows
   exactly as the closure creation and push helpers did.
   At a DEFER_RUN the
   proven abstract defer stack names the cleanups the run pops,
   and the eligible prefix of the batch splices in reverse
   registration order - watermark release, record discard
   binding the inline captures (or the closure operand of
   a closure-form record, through the guarded splice) per
   cleanup - above the operand the
   run preserves, with the rest of the batch on the segment
   record run; a cleanup error or exit leaves the remaining
   records for the frame error unwind, suppressed under the
   first outcome as on the VM. A record the splice does
   not consume - the segment run, the error unwind, a
   suspended frame pack - materializes its closure there,
   so capture modes, aliasing, finalizer order, and error
   suppression are the closure form's everywhere. A
   generator or
   asynchronous frame in the splice chain keeps a defer body in
   its own frame: the chain frame suspends with its records
   packed against the saved stack, which names no segment. A
   core method that enters no function and suspends nothing
   splices with its body the same way: its only frame-naming
   operand, the writeback slot, rebases into the inline locals
   at the transform copy, so the collection probe, array push,
   enumeration, and cold inline forms and the shared helper
   alike observe and write the merged frame's slot, and a hot
   callee or callback mutating a local collection pays no
   native frame for the method. Iterator methods, array sort,
   and the task, channel, and callback methods keep the callee
   unspliced: they enter a function, name place locals in
   trailing operands, block, or suspend. */

/* A match over a few enumeration variants compiles past
   100 bytecode bytes, so the callee budget covers that
   canonical small dispatch; the total spliced-byte budget
   per caller below bounds caller growth unchanged. */
#define FREYA_JIT_INLINE_MAX_CALLEE_BYTES 192
#define FREYA_JIT_INLINE_MAX_CALLEE_LOCALS 16
#define FREYA_JIT_INLINE_MAX_TOTAL_BYTES 2048
#define FREYA_JIT_INLINE_MAX_CAPTURES 16
/* Splice levels in one transformed chunk: a closure whose
   body calls a captured closure splices with the inner
   splice inside it, and so on to this depth. The chain of
   functions being transformed also bars a direct or
   method cycle; a guarded candidate may repeat to this
   depth, so a self-recursive closure unrolls this many
   levels and the deepest call keeps the shared helper.
   The cap is not the compile-time or code-size bound:
   the transform work budget bounds how many nested
   transforms one caller compilation runs, the total
   spliced-byte budget bounds the transformed chunk, and
   the callee locals bound bounds the inline area, so
   raising the cap only lets a deep wrapper chain use
   budget the shallower chain already could spend. */
#define FREYA_JIT_INLINE_MAX_NESTING 8

typedef struct {
    uint8_t *code;
    size_t count;
    size_t capacity;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
    int32_t *depths;
    FreyaJitInlineSite *sites;
    /* Per transformed offset: this byte starts an original
       caller instruction (an ordinary copy or a flagged
       call), as opposed to a generated instruction or a
       spliced body byte. The jump relocation pass keys on
       it, because a nested body of the caller function
       itself - a wrapper closure spliced inside itself -
       carries the same error function as the caller and
       must not claim caller offsets. */
    uint8_t *caller_insn;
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
    uint8_t *caller_insn;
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
    caller_insn =
        (uint8_t *)realloc(builder->caller_insn, capacity);
    if (code == NULL || error_function == NULL ||
        error_offset == NULL || inline_check == NULL ||
        depths == NULL || sites == NULL || caller_insn == NULL) {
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
        if (caller_insn != NULL)
            builder->caller_insn = caller_insn;
        return 0;
    }
    builder->code = code;
    builder->error_function = error_function;
    builder->error_offset = error_offset;
    builder->inline_check = inline_check;
    builder->depths = depths;
    builder->sites = sites;
    builder->caller_insn = caller_insn;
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
        builder->sites[builder->count + i].aux = 0;
        builder->sites[builder->count + i].nested = 0;
        builder->sites[builder->count + i].miss_offset = 0;
        builder->sites[builder->count + i].borrow_decl = NULL;
        builder->caller_insn[builder->count + i] = 0;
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
    free(builder->caller_insn);
    memset(builder, 0, sizeof *builder);
}

/* The Maybe and Result map and and_then core methods, the
   one core-method shape the transform rewrites (see the
   header). */
static int core_map_method(uint16_t method) {
    return method == FREYA_CORE_OPTION_MAP ||
           method == FREYA_CORE_OPTION_AND_THEN ||
           method == FREYA_CORE_RESULT_MAP ||
           method == FREYA_CORE_RESULT_AND_THEN;
}

/* Whether the core-method instruction at ip is the exact
   shape the rewrite proves: a map or and_then of two
   operands, no writeback slot, a result enumeration aux
   inside the program, a proven operand depth covering the
   receiver and callback, and scratch slots the generated
   local operands can name. Any other shape copies through
   to the shared helper unchanged. */
static int core_map_site(const FreyaCompiledProgram *program,
                         const FreyaChunk *chunk, size_t ip,
                         size_t length, int32_t depth,
                         size_t caller_max_locals) {
    return length == 9 && ip + 9 <= chunk->count &&
           core_map_method(freya_jit_read_u16(chunk, ip + 1)) &&
           freya_jit_read_u16(chunk, ip + 3) == 2 &&
           freya_jit_read_u16(chunk, ip + 5) == 0xFFFFu &&
           freya_jit_read_u16(chunk, ip + 7) <
               program->enum_count &&
           depth >= 2 && caller_max_locals + 2 <= 65536;
}

/* Whether the core-method instruction at ip splices with
   its callee body: a method that enters no other function
   and suspends nothing, whose only frame-naming operand
   is the writeback slot the transform rebases into the
   inline locals, exactly as a method call writeback
   rebases. The operands stand on the operand stack the
   splice offsets, the inline probe, push, enum, and cold
   forms and the shared helper alike read the rebased
   slot in the merged frame, and the helper resolves its
   span in the callee through the frame attribution, so a
   hot callee or callback pushing, popping, inserting,
   removing, or probing a local collection splices
   instead of paying a native frame per trip while the
   same body written in the caller ran inline. Excluded
   stay the methods that call back or pull: every
   iterator method (a pull enters the iterator and the
   adapter callbacks), the map and and_then rewrites
   above, and array sort (its comparator enters a
   function and its trailing place operands name frame
   locals the helper decodes from the original chunk),
   and the task, future, channel, join-handle, and
   callback methods, which block, suspend, or name
   foreign identity. Those keep the callee unspliced. */
static int core_method_spliceable(const FreyaChunk *chunk,
                                  size_t ip, size_t length,
                                  size_t max_locals) {
    uint16_t method;
    uint16_t argc;
    uint16_t writeback;
    if (length != 9 || ip + 9 > chunk->count) {
        return 0;
    }
    method = freya_jit_read_u16(chunk, ip + 1);
    argc = freya_jit_read_u16(chunk, ip + 3);
    writeback = freya_jit_read_u16(chunk, ip + 5);
    if (argc < 1 || argc > 3 ||
        (writeback != 0xFFFFu && writeback >= max_locals)) {
        return 0;
    }
    switch ((FreyaCoreMethod)method) {
    case FREYA_CORE_OPTION_IS_SOME:
    case FREYA_CORE_OPTION_IS_NONE:
    case FREYA_CORE_OPTION_VALUE_OR:
    case FREYA_CORE_RESULT_IS_SUCCESS:
    case FREYA_CORE_RESULT_IS_FAILURE:
    case FREYA_CORE_RESULT_VALUE_OR:
    case FREYA_CORE_ARRAY_PUSH:
    case FREYA_CORE_ARRAY_POP:
    case FREYA_CORE_ARRAY_INSERT:
    case FREYA_CORE_ARRAY_REMOVE:
    case FREYA_CORE_ARRAY_CONTAINS:
    case FREYA_CORE_ARRAY_REVERSE:
    case FREYA_CORE_ARRAY_JOIN:
    case FREYA_CORE_ARRAY_CLEAR:
    case FREYA_CORE_STRING_SPLIT:
    case FREYA_CORE_STRING_TRIM:
    case FREYA_CORE_STRING_STARTS_WITH:
    case FREYA_CORE_STRING_ENDS_WITH:
    case FREYA_CORE_STRING_CONTAINS:
    case FREYA_CORE_STRING_REPLACE:
    case FREYA_CORE_STRING_UPPER:
    case FREYA_CORE_STRING_LOWER:
    case FREYA_CORE_STRING_PARSE_INTEGER:
    case FREYA_CORE_STRING_PARSE_FLOAT:
    case FREYA_CORE_STRING_PARSE_I32:
    case FREYA_CORE_STRING_PARSE_U32:
    case FREYA_CORE_STRING_PARSE_U64:
    case FREYA_CORE_STRING_PARSE_F32:
    case FREYA_CORE_WRAPPING_ADD:
    case FREYA_CORE_WRAPPING_SUB:
    case FREYA_CORE_WRAPPING_MUL:
    case FREYA_CORE_STRING_BYTE_LEN:
    case FREYA_CORE_STRING_BYTES:
    case FREYA_CORE_STRING_BYTE_AT:
    case FREYA_CORE_STRING_CHARS:
    case FREYA_CORE_MAP_GET:
    case FREYA_CORE_MAP_GET_OR:
    case FREYA_CORE_MAP_INSERT:
    case FREYA_CORE_MAP_REMOVE:
    case FREYA_CORE_MAP_CONTAINS:
    case FREYA_CORE_MAP_KEYS:
    case FREYA_CORE_MAP_VALUES:
    case FREYA_CORE_MAP_ENTRIES:
    case FREYA_CORE_SET_ADD:
    case FREYA_CORE_SET_REMOVE:
    case FREYA_CORE_SET_CONTAINS:
    case FREYA_CORE_SET_ELEMENTS:
    case FREYA_CORE_COLLECTION_IS_EMPTY:
    case FREYA_CORE_COLLECTION_CLEAR:
    case FREYA_CORE_CONTAINER_CLONE:
    case FREYA_CORE_CONTAINER_SHARE:
        return 1;
    default:
        return 0;
    }
}

/* Bytes the generated map or and_then sequence adds
   around the callback call, charged against the total
   spliced-byte budget like a spliced body: the flagged
   entry, the scratch stores, the tag branch, the present
   loads, the wrap, the absent construction, the scratch
   releases, and the drain check total under this bound
   on every method. */
#define FREYA_JIT_CORE_MAP_SEQUENCE_BYTES 96

typedef struct {
    size_t entry_offset;
    size_t absent_jump;
    uint16_t method;
    uint16_t aux;
    size_t scratch;
    int32_t depth;
} CoreMapSite;

static int core_map_emit(Builder *builder, const uint8_t *bytes,
                         size_t count, size_t function_index,
                         size_t ip, int32_t depth) {
    return builder_emit(builder, bytes, count,
                        (uint32_t)function_index, (uint32_t)ip,
                        depth);
}

static void core_map_put_u16(uint8_t *bytes, size_t at,
                             uint16_t value) {
    bytes[at] = (uint8_t)(value & 0xff);
    bytes[at + 1] = (uint8_t)(value >> 8);
}

/* The generated sequence before the callback call: the
   flagged entry, the receiver and callback stored into
   the scratch inline locals (receiver at scratch,
   callback at scratch + 1, the callback splice binding
   past both), the borrowed variant tag branch, and the
   present path's callback copy and retained payload
   loads, leaving the operand stack exactly as a
   CALL_VALUE of one argument expects it. The tag is the
   variant index, so NOT over its payload word is true
   exactly for the present variant zero and false for
   every absent variant; no constant is invented for the
   comparison, because a transformed constant would not
   outlive the compilation the way the program-owned
   originals the emitters bake do. */
static int core_map_prefix(Builder *builder,
                           const FreyaChunk *chunk, size_t ip,
                           size_t length, size_t function_index,
                           int32_t depth, size_t scratch,
                           CoreMapSite *site) {
    int32_t below = depth - 2;
    uint8_t bytes[9];
    site->method = freya_jit_read_u16(chunk, ip + 1);
    site->aux = freya_jit_read_u16(chunk, ip + 7);
    site->scratch = scratch;
    site->depth = depth;
    site->entry_offset = builder->count;
    if (!core_map_emit(builder, chunk->code + ip, length,
                       function_index, ip, depth)) {
        return 0;
    }
    builder->caller_insn[site->entry_offset] = 1;
    builder->inline_check[site->entry_offset] = 10;
    builder->sites[site->entry_offset].base = (uint32_t)scratch;
    bytes[0] = (uint8_t)FREYA_OPCODE_STORE_LOCAL;
    core_map_put_u16(bytes, 1, (uint16_t)(scratch + 1));
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       depth)) {
        return 0;
    }
    core_map_put_u16(bytes, 1, (uint16_t)scratch);
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       depth - 1)) {
        return 0;
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_ENUM_TAG_PATH;
    core_map_put_u16(bytes, 1, (uint16_t)scratch);
    core_map_put_u16(bytes, 3, 0);
    if (!core_map_emit(builder, bytes, 5, function_index, ip,
                       below)) {
        return 0;
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_NOT;
    if (!core_map_emit(builder, bytes, 1, function_index, ip,
                       below + 1)) {
        return 0;
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_JUMP_IF_FALSE;
    memset(bytes + 1, 0, 4);
    site->absent_jump = builder->count;
    if (!core_map_emit(builder, bytes, 5, function_index, ip,
                       below + 1)) {
        return 0;
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_LOAD_LOCAL;
    core_map_put_u16(bytes, 1, (uint16_t)(scratch + 1));
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       below)) {
        return 0;
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_LOAD_PATH;
    core_map_put_u16(bytes, 1, (uint16_t)scratch);
    core_map_put_u16(bytes, 3, 1);
    bytes[5] = 2; /* enumeration payload step */
    core_map_put_u16(bytes, 6, 0);
    return core_map_emit(builder, bytes, 8, function_index, ip,
                         below + 1);
}

/* The generated sequence after the callback call, whose
   result stands on the operand stack: the map wrap, the
   receiver and callback scratch releases in the core
   method's argument order, the absent construction the
   branch lands on, its releases in the same order, and
   the finalizer drain check both paths join at. The
   entry site end offset lands just past the drain check,
   where a guard-miss helper result joins, the helper
   having drained already. */
static int core_map_suffix(Builder *builder, size_t function_index,
                           size_t ip, const CoreMapSite *site) {
    int32_t below = site->depth - 2;
    int map = site->method == FREYA_CORE_OPTION_MAP ||
              site->method == FREYA_CORE_RESULT_MAP;
    uint8_t bytes[9];
    size_t jump;
    size_t absent;
    int32_t rel;
    if (map) {
        bytes[0] = (uint8_t)FREYA_OPCODE_BUILD_ENUM;
        core_map_put_u16(bytes, 1, site->aux);
        core_map_put_u16(bytes, 3, 0);
        if (!core_map_emit(builder, bytes, 5, function_index, ip,
                           below + 1)) {
            return 0;
        }
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_RELEASE_LOCAL;
    core_map_put_u16(bytes, 1, (uint16_t)site->scratch);
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       below + 1)) {
        return 0;
    }
    core_map_put_u16(bytes, 1, (uint16_t)(site->scratch + 1));
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       below + 1)) {
        return 0;
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_JUMP;
    memset(bytes + 1, 0, 4);
    jump = builder->count;
    if (!core_map_emit(builder, bytes, 5, function_index, ip,
                       below + 1)) {
        return 0;
    }
    absent = builder->count;
    rel = (int32_t)(absent - (site->absent_jump + 5));
    memcpy(builder->code + site->absent_jump + 1, &rel, 4);
    if (site->method == FREYA_CORE_OPTION_MAP) {
        bytes[0] = (uint8_t)FREYA_OPCODE_VOID;
        if (!core_map_emit(builder, bytes, 1, function_index, ip,
                           below)) {
            return 0;
        }
    } else if (site->method == FREYA_CORE_RESULT_MAP) {
        bytes[0] = (uint8_t)FREYA_OPCODE_LOAD_PATH;
        core_map_put_u16(bytes, 1, (uint16_t)site->scratch);
        core_map_put_u16(bytes, 3, 1);
        bytes[5] = 2; /* enumeration payload step */
        core_map_put_u16(bytes, 6, 0);
        if (!core_map_emit(builder, bytes, 8, function_index, ip,
                           below)) {
            return 0;
        }
    } else {
        bytes[0] = (uint8_t)FREYA_OPCODE_TAKE_LOCAL;
        core_map_put_u16(bytes, 1, (uint16_t)site->scratch);
        if (!core_map_emit(builder, bytes, 3, function_index, ip,
                           below)) {
            return 0;
        }
    }
    if (map) {
        bytes[0] = (uint8_t)FREYA_OPCODE_BUILD_ENUM;
        core_map_put_u16(bytes, 1, site->aux);
        core_map_put_u16(bytes, 3, 1);
        if (!core_map_emit(builder, bytes, 5, function_index, ip,
                           below + 1)) {
            return 0;
        }
    }
    bytes[0] = (uint8_t)FREYA_OPCODE_RELEASE_LOCAL;
    core_map_put_u16(bytes, 1, (uint16_t)site->scratch);
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       below + 1)) {
        return 0;
    }
    core_map_put_u16(bytes, 1, (uint16_t)(site->scratch + 1));
    if (!core_map_emit(builder, bytes, 3, function_index, ip,
                       below + 1)) {
        return 0;
    }
    rel = (int32_t)(builder->count - (jump + 5));
    memcpy(builder->code + jump + 1, &rel, 4);
    bytes[0] = (uint8_t)FREYA_OPCODE_VOID;
    {
        size_t drain = builder->count;
        if (!core_map_emit(builder, bytes, 1, function_index, ip,
                           below + 1)) {
            return 0;
        }
        builder->inline_check[drain] = 11;
    }
    builder->sites[site->entry_offset].end_offset =
        (uint32_t)builder->count;
    return 1;
}

/* Call-like and frame-identity opcodes a general leaf must not
   contain: anything that enters another function or suspends.
   A spliceable core method is the one exception the scan
   admits beside this list: it enters nothing, and its
   writeback slot rebases into the inline locals at the
   transform copy. Closure creation is a leaf opcode: its
   operands are the
   closure function index and the capture count, and the
   capture values are already on the operand stack, retained
   by the capture loads the transform remaps to the inline
   locals, so a factory body splices and the splice exit
   release drops the local references the created closure
   retained its own copies of, exactly as the factory frame
   exit did. Every other opcode the general path emits is
   spliced exactly: its helper, when it has one, resolves
   spans and chunk operands in the callee through the frame
   attribution. */
static int general_leaf_opcode(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_CALL:
    case FREYA_OPCODE_CALL_METHOD:
    case FREYA_OPCODE_CALL_VALUE:
    case FREYA_OPCODE_CALL_CORE_METHOD:
    case FREYA_OPCODE_CALL_DYNAMIC:
    case FREYA_OPCODE_CALL_BUILTIN:
    case FREYA_OPCODE_CALL_STD:
    case FREYA_OPCODE_MAKE_ITERATOR:
    case FREYA_OPCODE_ITER_NEXT:
    case FREYA_OPCODE_YIELD:
    case FREYA_OPCODE_AWAIT:
        return 0;
    default:
        return 1;
    }
}

/* Whether a chunk pushes a deferred cleanup anywhere.
   A borrowed dynamic splice is barred when any frame in
   the splice chain carries one: deferred cleanups run on
   an error unwind before the frame slots release, and
   the borrow restore rides that release, so a cleanup
   could otherwise observe the dynamic value with its
   concrete slot void. */
static int chunk_has_defer(const FreyaChunk *chunk) {
    size_t ip = 0;
    while (ip < chunk->count) {
        size_t length =
            freya_bytecode_instruction_length(chunk, ip);
        if (length == 0) {
            return 1;
        }
        if ((FreyaOpcode)chunk->code[ip] ==
            FREYA_OPCODE_DEFER_PUSH) {
            return 1;
        }
        ip += length;
    }
    return 0;
}

/* The one structure declaration of this name, or NULL
   when the name is absent or names declarations in more
   than one module: a nested plain field proof reads the
   declaration it finds, so the name must name exactly
   the declaration the field value carries. The candidate
   self declaration itself needs no uniqueness, because
   the entry guard compares the concrete declaration
   pointer and a same-named declaration from another
   module simply guard-misses. */
static const FreyaIrStructDecl *borrow_unique_struct_decl(
    const FreyaCompiledProgram *program, const char *name) {
    const FreyaIrStructDecl *found = NULL;
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < program->struct_count; i++) {
        const FreyaIrStructDecl *decl = program->structs[i];
        if (decl == NULL || decl->name == NULL ||
            strcmp(decl->name, name) != 0) {
            continue;
        }
        if (found != NULL) {
            return NULL;
        }
        found = decl;
    }
    return found;
}

static const FreyaIrEnumDecl *borrow_unique_enum_decl(
    const FreyaCompiledProgram *program, const char *name) {
    const FreyaIrEnumDecl *found = NULL;
    size_t i;
    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < program->enum_count; i++) {
        const FreyaIrEnumDecl *decl = program->enums[i];
        if (decl == NULL || decl->name == NULL ||
            strcmp(decl->name, name) != 0) {
            continue;
        }
        if (found != NULL) {
            return NULL;
        }
        found = decl;
    }
    return found;
}

/* Whether a field type is plain under the header proof:
   scalars, range, pointer, and string leaves, and
   structure, tuple, and enumeration types whose nested
   fields and payloads are plain in turn. Retaining and
   releasing a plain copy adjusts only string counts and
   pools slot storage; no finalizer queues and no
   collector root buffers. A reference or shared form, a generic
   instantiation, a foreign layout, and every array-like
   kind are not plain. The visited declarations bound the
   walk over a recursive type: a declaration already on
   the path is plain exactly when the frame checking it
   proves every field, which the outer frames still do. */
#define FREYA_JIT_BORROW_PLAIN_MAX_DECLS 16

static int borrow_plain_type(const FreyaCompiledProgram *program,
                             const FreyaIrType *type,
                             const void **visited,
                             size_t visited_count) {
    size_t i;
    if (type == NULL || type->binding_is_reference ||
        type->is_shared) {
        return 0;
    }
    if (type->kind < FREYA_TYPE_STRING ||
        type->kind == FREYA_TYPE_RANGE ||
        type->kind == FREYA_TYPE_PTR ||
        type->kind == FREYA_TYPE_STRING) {
        return 1;
    }
    if (type->kind == FREYA_TYPE_TUPLE) {
        for (i = 0; i < type->params.count; i++) {
            const FreyaIrType *elem =
                *(FreyaIrType *const *)freya_vec_get(
                    &type->params, i);
            if (!borrow_plain_type(program, elem, visited,
                                   visited_count)) {
                return 0;
            }
        }
        return 1;
    }
    if (type->kind == FREYA_TYPE_STRUCT) {
        const FreyaIrStructDecl *decl;
        if (type->type_args.count != 0) {
            return 0;
        }
        decl = borrow_unique_struct_decl(program,
                                         type->struct_name);
        if (decl == NULL ||
            decl->representation != FREYA_REPR_NONE ||
            decl->type_params.count != 0) {
            return 0;
        }
        for (i = 0; i < visited_count; i++) {
            if (visited[i] == (const void *)decl) {
                return 1;
            }
        }
        if (visited_count >= FREYA_JIT_BORROW_PLAIN_MAX_DECLS) {
            return 0;
        }
        visited[visited_count] = (const void *)decl;
        for (i = 0; i < decl->fields.count; i++) {
            const FreyaIrStructField *entry =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, i);
            if (entry == NULL || entry->is_reference ||
                !borrow_plain_type(program, entry->type,
                                   visited,
                                   visited_count + 1)) {
                return 0;
            }
        }
        return 1;
    }
    if (type->kind == FREYA_TYPE_ENUM) {
        const FreyaIrEnumDecl *decl;
        if (type->type_args.count != 0) {
            return 0;
        }
        decl = borrow_unique_enum_decl(program,
                                       type->struct_name);
        if (decl == NULL || decl->type_params.count != 0) {
            return 0;
        }
        for (i = 0; i < visited_count; i++) {
            if (visited[i] == (const void *)decl) {
                return 1;
            }
        }
        if (visited_count >= FREYA_JIT_BORROW_PLAIN_MAX_DECLS) {
            return 0;
        }
        visited[visited_count] = (const void *)decl;
        for (i = 0; i < decl->variants.count; i++) {
            const FreyaIrEnumVariant *variant =
                (const FreyaIrEnumVariant *)freya_vec_get(
                    &decl->variants, i);
            if (variant == NULL ||
                (variant->payload != NULL &&
                 !borrow_plain_type(program, variant->payload,
                                    visited,
                                    visited_count + 1))) {
                return 0;
            }
        }
        return 1;
    }
    return 0;
}

/* The concrete structure declaration a borrowed dynamic
   splice may move, or NULL: the candidate self parameter
   is a structure whose every field is either plain under
   borrow_plain_type or a heap field the entry
   snapshot-retains, at most
   FREYA_JIT_BORROW_MAX_HEAP_FIELDS heap fields in all.
   A reference field, a generic instantiation, or a
   foreign layout keeps the retained copy. */
static const FreyaIrStructDecl *borrow_struct_decl(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *callee) {
    const FreyaIrParam *self;
    size_t i;
    if (callee->arity == 0 || callee->param_kinds == NULL ||
        callee->param_kinds[0] != FREYA_TYPE_STRUCT ||
        callee->decl == NULL ||
        callee->decl->params.count == 0) {
        return NULL;
    }
    self = (const FreyaIrParam *)freya_vec_get(
        &callee->decl->params, 0);
    if (self == NULL || self->type == NULL ||
        self->is_reference ||
        self->type->kind != FREYA_TYPE_STRUCT ||
        self->type->struct_name == NULL ||
        self->type->type_args.count != 0) {
        return NULL;
    }
    for (i = 0; i < program->struct_count; i++) {
        const FreyaIrStructDecl *decl = program->structs[i];
        size_t field;
        size_t heap_fields = 0;
        if (decl == NULL || decl->name == NULL ||
            strcmp(decl->name, self->type->struct_name) != 0) {
            continue;
        }
        if (decl->representation != FREYA_REPR_NONE ||
            decl->type_params.count != 0) {
            return NULL;
        }
        for (field = 0; field < decl->fields.count; field++) {
            const FreyaIrStructField *entry =
                (const FreyaIrStructField *)freya_vec_get(
                    &decl->fields, field);
            const void *visited[
                FREYA_JIT_BORROW_PLAIN_MAX_DECLS];
            if (entry == NULL || entry->type == NULL ||
                entry->is_reference ||
                entry->type->binding_is_reference) {
                return NULL;
            }
            if (freya_jit_borrow_heap_kind(entry->type->kind)) {
                /* A string or array-like field, bare or
                   SHARED shell alike, snapshot-retains. */
                heap_fields++;
                continue;
            }
            visited[0] = (const void *)decl;
            if (!borrow_plain_type(program, entry->type,
                                   visited, 1)) {
                return NULL;
            }
        }
        if (heap_fields > FREYA_JIT_BORROW_MAX_HEAP_FIELDS) {
            return NULL;
        }
        return decl;
    }
    return NULL;
}

/* Whether a field-only store path rooted at self stays
   inside the borrowed structure: every step names a
   field of the structure or plain nested structure or
   tuple the previous step reached, so the store lands in
   the moved field storage or replaces a whole field the
   proof classified. A step through a heap field - into
   an array, a dynamic value, a closure - would mutate
   an object the snapshot only retains, where the copy
   path mutation and its error discard differ, and keeps
   the retained copy. */
static int borrow_store_path_proven(
    const FreyaCompiledProgram *program,
    const FreyaIrStructDecl *decl, const FreyaChunk *chunk,
    size_t ip, uint16_t steps) {
    const FreyaIrStructDecl *container = decl;
    const FreyaIrType *tuple = NULL;
    uint16_t step;
    for (step = 0; step < steps; step++) {
        uint16_t field = freya_jit_read_u16(
            chunk, ip + 6 + (size_t)step * 3);
        const FreyaIrType *type;
        if (tuple != NULL) {
            if (field >= tuple->params.count) {
                return 0;
            }
            type = *(FreyaIrType *const *)freya_vec_get(
                &tuple->params, field);
        } else {
            const FreyaIrStructField *entry;
            if (container == NULL ||
                field >= container->fields.count) {
                return 0;
            }
            entry = (const FreyaIrStructField *)freya_vec_get(
                &container->fields, field);
            if (entry == NULL || entry->is_reference) {
                return 0;
            }
            type = entry->type;
        }
        if (type == NULL || type->binding_is_reference) {
            return 0;
        }
        if (step + 1 == steps) {
            return 1;
        }
        tuple = NULL;
        container = NULL;
        if (type->kind == FREYA_TYPE_TUPLE && !type->is_shared) {
            tuple = type;
        } else if (type->kind == FREYA_TYPE_STRUCT &&
                   type->type_args.count == 0 &&
                   !type->is_shared) {
            container = borrow_unique_struct_decl(
                program, type->struct_name);
            if (container == NULL ||
                container->representation != FREYA_REPR_NONE ||
                container->type_params.count != 0) {
                return 0;
            }
        } else {
            return 0;
        }
    }
    return 0;
}

/* The borrowed-self proof over a candidate body, as the
   file header states it: reachable instructions only, a
   whitelist of total instructions plus failing ones that
   all run before the first self field mutation, and no
   instruction that calls, suspends, captures, references,
   defers, or rebinds self. Anything outside the proof
   keeps the retained copy splice. */
static int dynamic_borrow_leaf(
    const FreyaCompiledProgram *program,
    const FreyaIrStructDecl *decl, const FreyaChunk *chunk) {
    uint8_t *reachable;
    size_t *work;
    size_t work_count = 0;
    size_t ip;
    int backward = 0;
    int mutation_seen = 0;
    int error_seen = 0;
    int ok = 0;
    if (chunk->count == 0) {
        return 0;
    }
    reachable = (uint8_t *)calloc(chunk->count, 1);
    work = (size_t *)malloc(chunk->count * sizeof *work);
    if (reachable == NULL || work == NULL) {
        free(reachable);
        free(work);
        return 0;
    }
    work[work_count++] = 0;
    while (work_count > 0) {
        size_t length;
        FreyaOpcode opcode;
        ip = work[--work_count];
        if (ip >= chunk->count || reachable[ip]) {
            continue;
        }
        length = freya_bytecode_instruction_length(chunk, ip);
        if (length == 0) {
            goto done;
        }
        reachable[ip] = 1;
        opcode = (FreyaOpcode)chunk->code[ip];
        if (freya_opcode_is_jump(opcode)) {
            int64_t target = (int64_t)ip + 5 +
                             freya_jit_read_i32(chunk, ip + 1);
            if (target < 0 ||
                target >= (int64_t)chunk->count) {
                goto done;
            }
            if ((size_t)target < ip) {
                backward = 1;
            }
            work[work_count++] = (size_t)target;
            if (opcode == FREYA_OPCODE_JUMP) {
                continue;
            }
        }
        if (opcode != FREYA_OPCODE_RETURN &&
            ip + length < chunk->count) {
            work[work_count++] = ip + length;
        }
    }
    ip = 0;
    while (ip < chunk->count) {
        size_t length =
            freya_bytecode_instruction_length(chunk, ip);
        FreyaOpcode opcode;
        int mutation = 0;
        int may_error = 0;
        if (length == 0) {
            goto done;
        }
        if (!reachable[ip]) {
            ip += length;
            continue;
        }
        opcode = (FreyaOpcode)chunk->code[ip];
        switch (opcode) {
        case FREYA_OPCODE_STORE_PATH: {
            uint16_t root = freya_jit_read_u16(chunk, ip + 1);
            uint16_t steps = freya_jit_read_u16(chunk, ip + 3);
            uint16_t step;
            int field_only = steps > 0;
            for (step = 0; step < steps; step++) {
                if (chunk->code[ip + 5 + (size_t)step * 3] !=
                    0) {
                    field_only = 0;
                }
            }
            if (root == 0) {
                if (!field_only ||
                    !borrow_store_path_proven(program, decl,
                                              chunk, ip,
                                              steps)) {
                    goto done;
                }
                mutation = 1;
            } else if (!field_only) {
                may_error = 1;
            }
            break;
        }
        case FREYA_OPCODE_LOAD_PATH: {
            uint16_t steps = freya_jit_read_u16(chunk, ip + 3);
            uint16_t step;
            for (step = 0; step < steps; step++) {
                if (chunk->code[ip + 5 + (size_t)step * 3] !=
                    0) {
                    may_error = 1;
                }
            }
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL:
        case FREYA_OPCODE_RELEASE_LOCAL:
            if (freya_jit_read_u16(chunk, ip + 1) == 0) {
                goto done;
            }
            break;
        case FREYA_OPCODE_INC_LOCAL:
            if (freya_jit_read_u16(chunk, ip + 1) == 0) {
                goto done;
            }
            may_error = 1;
            break;
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_MUL_INTEGER:
        case FREYA_OPCODE_NEG_INTEGER:
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_MOD_INTEGER:
        case FREYA_OPCODE_FLOOR_DIV_INTEGER:
        case FREYA_OPCODE_POW_INTEGER:
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
        case FREYA_OPCODE_INDEX_LOAD:
            may_error = 1;
            break;
        case FREYA_OPCODE_CONST:
        case FREYA_OPCODE_VOID:
        case FREYA_OPCODE_TRUE:
        case FREYA_OPCODE_FALSE:
        case FREYA_OPCODE_LOAD_LOCAL:
        case FREYA_OPCODE_POP:
        case FREYA_OPCODE_DUP:
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_FLOOR_DIV_FLOAT:
        case FREYA_OPCODE_POW_FLOAT:
        case FREYA_OPCODE_NEG_FLOAT:
        case FREYA_OPCODE_NOT:
        case FREYA_OPCODE_EQ_INTEGER:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_EQ_BOOLEAN:
        case FREYA_OPCODE_EQ_STRING:
        case FREYA_OPCODE_EQ_ENUM:
        case FREYA_OPCODE_EQ_RANGE:
        case FREYA_OPCODE_EQ_TUPLE:
        case FREYA_OPCODE_EQ_COLLECTION:
        case FREYA_OPCODE_EQ_IDENTITY:
        case FREYA_OPCODE_NE_INTEGER:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_NE_BOOLEAN:
        case FREYA_OPCODE_NE_STRING:
        case FREYA_OPCODE_NE_ENUM:
        case FREYA_OPCODE_NE_RANGE:
        case FREYA_OPCODE_NE_TUPLE:
        case FREYA_OPCODE_NE_IDENTITY:
        case FREYA_OPCODE_LT_INTEGER:
        case FREYA_OPCODE_LE_INTEGER:
        case FREYA_OPCODE_GT_INTEGER:
        case FREYA_OPCODE_GE_INTEGER:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT:
        case FREYA_OPCODE_LT_STRING:
        case FREYA_OPCODE_LE_STRING:
        case FREYA_OPCODE_GT_STRING:
        case FREYA_OPCODE_GE_STRING:
        case FREYA_OPCODE_JUMP:
        case FREYA_OPCODE_JUMP_IF_FALSE:
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP:
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP:
        case FREYA_OPCODE_RETURN:
        case FREYA_OPCODE_CONCAT:
        case FREYA_OPCODE_BUILD_ARRAY:
        case FREYA_OPCODE_BUILD_STRUCT:
        case FREYA_OPCODE_BUILD_STRUCT_FUSED:
        case FREYA_OPCODE_BUILD_TUPLE_FUSED:
        case FREYA_OPCODE_BUILD_ARRAY_FUSED:
        case FREYA_OPCODE_BUILD_ENUM_FUSED:
        case FREYA_OPCODE_FIELD_LOAD:
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
        case FREYA_OPCODE_BIT_NOT_INTEGER:
        case FREYA_OPCODE_BUILD_RANGE:
        case FREYA_OPCODE_BUILD_ENUM:
        case FREYA_OPCODE_ENUM_TAG:
        case FREYA_OPCODE_BUILD_TUPLE:
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE:
        case FREYA_OPCODE_TO_STRING_INTEGER:
        case FREYA_OPCODE_TO_STRING_FLOAT:
        case FREYA_OPCODE_TO_STRING_BOOLEAN:
        case FREYA_OPCODE_TO_STRING_CHARACTER:
        case FREYA_OPCODE_BUILD_COLLECTION:
            break;
        default:
            goto done;
        }
        if (may_error) {
            if (mutation_seen) {
                goto done;
            }
            error_seen = 1;
        }
        if (mutation) {
            if (backward && error_seen) {
                goto done;
            }
            mutation_seen = 1;
        }
        ip += length;
    }
    ok = 1;
done:
    free(reachable);
    free(work);
    return ok;
}

/* One spliceable callee body: either the callee chunk
   itself (a leaf), or the callee chunk after its own
   general inlining transform (nested), in which every
   call-like opcode is a flagged splice of its own. The
   nested form is what lets a closure that calls a
   captured closure splice into its caller with the inner
   splice inside it, instead of paying a native frame for
   the outer call on every iteration. depths is the proven
   operand depth at every body offset (general form);
   locals and bytes count the whole body, inline area of
   the nested splices included. */
typedef struct {
    FreyaJitInlined nested;
    int has_nested;
    int32_t *depths;
    size_t max_stack;
    size_t locals;
    size_t bytes;
} CalleePlan;

static void callee_plan_free(CalleePlan *plan) {
    if (plan->has_nested) {
        freya_jit_inlined_free(&plan->nested);
    } else {
        free(plan->depths);
    }
    memset(plan, 0, sizeof *plan);
}

/* Whether the MAKE_CLOSURE at make_offset, immediately
   followed by the DEFER_PUSH at push_offset, registers a
   proven-local cleanup whose captures fit the record
   inline: the synthesized cleanup lambda never escapes
   the record, so the closure it would allocate has the
   record as its only consumer. The cleanup is a
   synchronous arity-zero body whose capture count matches
   the creation operand and fits the inline bound, the
   watermark names a local of this chunk, the proven
   operand depth holds the captures, and no jump lands on
   the push - landing there would see the closure operand
   the flagged registration never built, where landing on
   the creation itself sees the captures exactly as the
   unflagged sequence does. */
static int defer_register_site(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *caller, size_t make_offset,
    size_t push_offset, int32_t depth,
    const uint8_t *jump_target) {
    const FreyaChunk *chunk = &caller->chunk;
    uint16_t cleanup = freya_jit_read_u16(chunk, make_offset + 1);
    uint16_t captures =
        freya_jit_read_u16(chunk, make_offset + 3);
    const FreyaCompiledFunction *fn;
    if (jump_target == NULL || jump_target[push_offset] ||
        captures > FREYA_DEFER_INLINE_CAPTURES ||
        depth < (int32_t)captures ||
        cleanup >= program->function_count ||
        freya_jit_read_u16(chunk, push_offset + 1) >
            caller->max_locals) {
        return 0;
    }
    fn = &program->functions[cleanup];
    return fn->capture_count == captures && fn->arity == 0 &&
           !fn->is_generator && !fn->is_async && !fn->is_foreign &&
           !fn->is_native;
}

static int inline_callees(const FreyaCompiledProgram *program,
                          size_t function_index,
                          size_t caller_max_stack, int general,
                          const int32_t *caller_depths,
                          const size_t *chain, size_t chain_len,
                          size_t *work, FreyaJitInlined *out);

/* Whether the callee may be spliced, and the body to
   splice when it may. A leaf splices as itself. A general
   callee whose only call-like opcodes are direct, method,
   closure, and dynamic calls splices as its own inlined
   transform; a call in that transform that could not
   splice keeps the shared helper, which is sound because
   the flagged entry counts the spliced frame in the
   shared depth while the body runs, so the helper enters
   at the spliced callee's depth, its error attribution
   and writeback slot are rebased with the body, and its
   frame is separate from the inline area. A Maybe or
   Result map or and_then core method of the rewritten
   shape splices the same way, as its generated branch
   and callback call or, where the nested transform could
   not rewrite it, as the shared core-method helper: the
   shape has no writeback slot naming the callee frame,
   and its operands stand on the operand stack the splice
   offsets. Closure creation splices the same way, in a
   leaf body or a nested one: the capture values stand on
   the operand stack and its operands name no frame, so a
   factory, a closure-creating callback candidate, and a
   map or and_then callback creating a closure all splice
   behind the same flagged entry, guard, depth count, and
   exit release as any other body. A deferred cleanup
   splices the same way, in a leaf body or a nested one:
   its watermark rebases into the inline locals and its
   record names the segment bound, so the cleanup runs in
   the callee's destruction order without a callee frame.
   A core method that enters no function splices the same
   way, its writeback slot rebased into the inline locals
   so the inline forms and the shared helper alike write
   the merged frame's slot the callee frame's slot became.
   Every other core method, builtin, and std calls,
   iteration, and suspension keep the callee unspliced,
   exactly as the leaf rule did: their operands or
   suspension state name the callee frame itself. */
static int callee_plan(const FreyaCompiledProgram *program,
                       size_t callee_index, uint16_t argc,
                       int general, int allow_captures,
                       int allow_repeat, const size_t *chain,
                       size_t chain_len, size_t budget,
                       size_t *work, CalleePlan *plan) {
    const FreyaCompiledFunction *callee;
    FreyaJitKind kind = FREYA_JIT_NONE;
    size_t max_stack = 0;
    size_t ip = 0;
    size_t i;
    int32_t *depths;
    int leaf = 1;
    int spliceable = 1;
    int ok;
    memset(plan, 0, sizeof *plan);
    if (callee_index >= program->function_count) {
        return 0;
    }
    if (!allow_repeat) {
        for (i = 0; i < chain_len; i++) {
            if (chain[i] == callee_index) {
                return 0; /* no direct recursion unrolling */
            }
        }
    }
    callee = &program->functions[callee_index];
    /* noinline() is honored unconditionally; inline() raises
       the size and locals budgets fourfold. Both remain
       hints within the splice rules below. */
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
    if (general && chunk_has_defer(&callee->chunk)) {
        /* A defer body splices only into a synchronous
           chain: a generator or asynchronous frame in the
           chain suspends with its defer records packed
           against the saved stack, and a segment record
           registered inside it would pack with a watermark
           naming inline locals the saved stack layout does
           not carry. The callee keeps its own frame there,
           where its cleanups run before it returns. */
        for (i = 0; i < chain_len; i++) {
            if (chain[i] < program->function_count &&
                (program->functions[chain[i]].is_generator ||
                 program->functions[chain[i]].is_async)) {
                return 0;
            }
        }
    }
    while (ip < callee->chunk.count) {
        size_t length =
            freya_bytecode_instruction_length(&callee->chunk, ip);
        FreyaOpcode opcode = (FreyaOpcode)callee->chunk.code[ip];
        if (length == 0) {
            return 0;
        }
        if (general ? !general_leaf_opcode(opcode) &&
                          !(opcode ==
                                FREYA_OPCODE_CALL_CORE_METHOD &&
                            core_method_spliceable(
                                &callee->chunk, ip, length,
                                callee->max_locals))
                    : opcode == FREYA_OPCODE_CALL || length > 5) {
            leaf = 0;
            if (opcode != FREYA_OPCODE_CALL &&
                opcode != FREYA_OPCODE_CALL_METHOD &&
                opcode != FREYA_OPCODE_CALL_VALUE &&
                opcode != FREYA_OPCODE_CALL_DYNAMIC &&
                opcode != FREYA_OPCODE_MAKE_CLOSURE &&
                !(opcode == FREYA_OPCODE_CALL_CORE_METHOD &&
                  (core_method_spliceable(
                       &callee->chunk, ip, length,
                       callee->max_locals) ||
                   (length == 9 &&
                    ip + 9 <= callee->chunk.count &&
                    core_map_method(freya_jit_read_u16(
                        &callee->chunk, ip + 1)) &&
                    freya_jit_read_u16(&callee->chunk,
                                       ip + 3) == 2 &&
                    freya_jit_read_u16(&callee->chunk,
                                       ip + 5) == 0xFFFFu)))) {
                spliceable = 0;
            }
        }
        ip += length;
    }
    if (general && chunk_has_defer(&callee->chunk)) {
        /* A defer body splices as its own transform even
           when it is otherwise a leaf, so the transform can
           splice its cleanup bodies at their DEFER_RUN
           sites; when it cannot, the identity body below
           still splices with the segment record. */
        leaf = 0;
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
    if (leaf) {
        plan->max_stack = max_stack;
        plan->locals = callee->max_locals;
        plan->bytes = callee->chunk.count;
        if (general) {
            plan->depths = depths;
        } else {
            free(depths);
        }
        if (plan->bytes > budget) {
            callee_plan_free(plan);
            return 0;
        }
        return 1;
    }
    if (!general || !spliceable || kind != FREYA_JIT_GENERAL ||
        chain_len >= FREYA_JIT_INLINE_MAX_NESTING) {
        free(depths);
        return 0;
    }
    {
        size_t nested_chain[FREYA_JIT_INLINE_MAX_NESTING + 1];
        for (i = 0; i < chain_len; i++) {
            nested_chain[i] = chain[i];
        }
        nested_chain[chain_len] = callee_index;
        ok = inline_callees(program, callee_index, max_stack, 1,
                            depths, nested_chain, chain_len + 1,
                            work, &plan->nested);
    }
    if (!ok) {
        /* No inner site spliced (no candidate, past the
           nesting cap, work budget spent): the body is the
           callee chunk itself, identity-mapped, and its
           calls keep the shared helper at the depth the
           splice counts. Splicing the outer frame is
           still the win. */
        FreyaJitInlined *body = &plan->nested;
        size_t count = callee->chunk.count;
        size_t i2;
        memset(body, 0, sizeof *body);
        body->chunk.code = (uint8_t *)malloc(count);
        body->chunk.constants = (FreyaValue *)malloc(
            (callee->chunk.constant_count == 0
                 ? 1
                 : callee->chunk.constant_count) *
            sizeof *body->chunk.constants);
        body->error_function =
            (uint32_t *)malloc(count * sizeof *body->error_function);
        body->error_offset =
            (uint32_t *)malloc(count * sizeof *body->error_offset);
        body->inline_check = (uint8_t *)calloc(count, 1);
        body->constant_ptrs = (const FreyaValue **)malloc(
            (callee->chunk.constant_count == 0
                 ? 1
                 : callee->chunk.constant_count) *
            sizeof *body->constant_ptrs);
        body->sites = (FreyaJitInlineSite *)malloc(
            count * sizeof *body->sites);
        if (body->chunk.code == NULL ||
            body->chunk.constants == NULL ||
            body->error_function == NULL ||
            body->error_offset == NULL ||
            body->inline_check == NULL ||
            body->constant_ptrs == NULL || body->sites == NULL) {
            freya_jit_inlined_free(body);
            free(depths);
            return 0;
        }
        memcpy(body->chunk.code, callee->chunk.code, count);
        body->chunk.count = count;
        body->chunk.capacity = count;
        if (callee->chunk.constant_count > 0) {
            memcpy(body->chunk.constants, callee->chunk.constants,
                   callee->chunk.constant_count *
                       sizeof *body->chunk.constants);
        }
        body->chunk.constant_count = callee->chunk.constant_count;
        body->chunk.constant_capacity =
            callee->chunk.constant_count;
        for (i2 = 0; i2 < count; i2++) {
            body->error_function[i2] = (uint32_t)callee_index;
            body->error_offset[i2] = (uint32_t)i2;
            body->sites[i2].candidate = -1;
            body->sites[i2].captures = 0;
            body->sites[i2].base = 0;
            body->sites[i2].end_offset = 0;
            body->sites[i2].aux = 0;
            body->sites[i2].nested = 0;
            body->sites[i2].miss_offset = 0;
            body->sites[i2].borrow_decl = NULL;
        }
        for (i2 = 0; i2 < callee->chunk.constant_count; i2++) {
            body->constant_ptrs[i2] = &callee->chunk.constants[i2];
        }
        body->depths = depths;
        body->max_stack = max_stack;
        body->function = *callee;
        body->function.chunk = body->chunk;
    } else {
        free(depths);
    }
    plan->has_nested = 1;
    plan->depths = plan->nested.depths;
    plan->max_stack = plan->nested.max_stack;
    plan->locals = plan->nested.function.max_locals;
    plan->bytes = plan->nested.chunk.count;
    if (plan->locals >
            (size_t)FREYA_JIT_INLINE_MAX_CALLEE_LOCALS *
                    (callee->inline_hint > 0 ? 4 : 1) +
                FREYA_JIT_INLINE_MAX_CALLEE_LOCALS ||
        plan->bytes > budget) {
        callee_plan_free(plan);
        return 0;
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

/* Deferred cleanup splice plans for one chunk, by
   DEFER_RUN offset. A dataflow over the chunk proves the
   abstract defer stack - the registration sites whose
   records stand on the shared defer stack, oldest first -
   at every instruction: entry is empty, a DEFER_PUSH
   appends its site, a DEFER_RUN pops its count, and a
   join whose predecessors disagree, a stack past the
   depth bound, or a run popping past the proven stack
   makes the state unknown and its runs keep the segment
   record run. A run plan names the eligible cleanups it
   pops, last registered first, up to the candidate
   bound; the rest of the batch keeps the segment run.
   A cleanup is eligible when its MAKE_CLOSURE stands
   right before the push and it is a synchronous arity
   zero body inside the splice size, locals, and capture
   bounds, exactly as a guarded closure candidate. The
   generated sequence binds each discarded record above
   the operand the run preserves, exactly as the single
   cleanup sequence did, so a run splices only at operand
   depth zero, or at depth one when the batch is a single
   cleanup or the preserved operand is a scalar or string
   return value: a heap preserved operand releases on the
   error unwind before the remaining cleanups of a batch,
   where the VM releases it after the batch, and its
   finalizer would order against them differently. A deeper
   run, whose temporaries below the preserved operand the VM
   releases before the batch, a generator or asynchronous
   frame anywhere in the splice
   chain, and a cleanup past the bounds keep the segment
   run, where the records pack against the suspended
   stack or the operand stack the sequence cannot name.
   Returns NULL when no run in the chunk splices. */
#define FREYA_JIT_INLINE_MAX_DEFER_DEPTH 16

typedef struct {
    int32_t cleanup;
    uint16_t watermark;
} DeferStep;

typedef struct {
    DeferStep steps[FREYA_JIT_INLINE_MAX_CANDIDATES];
    size_t count;
    size_t remaining;
} DeferRunPlan;

typedef struct {
    int32_t cleanup;
    uint16_t watermark;
} DeferPushInfo;

typedef struct {
    int16_t length; /* -2 unvisited, -1 unknown */
    int32_t stack[FREYA_JIT_INLINE_MAX_DEFER_DEPTH];
} DeferState;

static DeferRunPlan *defer_run_plans(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *caller,
    const int32_t *caller_depths, const size_t *chain,
    size_t chain_len) {
    const FreyaChunk *chunk = &caller->chunk;
    DeferRunPlan *plans = NULL;
    DeferPushInfo *pushes = NULL;
    int32_t *push_at = NULL;
    uint8_t *boundary = NULL;
    DeferState *states = NULL;
    size_t *worklist = NULL;
    size_t push_count = 0;
    size_t work_count = 0;
    size_t ip = 0;
    size_t prev = SIZE_MAX;
    size_t i;
    int any = 0;
    if (caller->is_generator || caller->is_async ||
        caller->max_locals > 65534 || chunk->count == 0) {
        return NULL;
    }
    for (i = 0; i < chain_len; i++) {
        if (chain[i] >= program->function_count ||
            program->functions[chain[i]].is_generator ||
            program->functions[chain[i]].is_async) {
            return NULL;
        }
    }
    plans = (DeferRunPlan *)calloc(chunk->count, sizeof *plans);
    pushes = (DeferPushInfo *)malloc(chunk->count *
                                     sizeof *pushes);
    push_at = (int32_t *)malloc(chunk->count * sizeof *push_at);
    boundary = (uint8_t *)calloc(chunk->count, 1);
    states = (DeferState *)malloc(chunk->count * sizeof *states);
    worklist = (size_t *)malloc((2 * chunk->count + 2) *
                                sizeof *worklist);
    if (plans == NULL || pushes == NULL || push_at == NULL ||
        boundary == NULL || states == NULL || worklist == NULL) {
        goto done;
    }
    for (i = 0; i < chunk->count; i++) {
        push_at[i] = -1;
        states[i].length = -2;
    }
    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length =
            freya_bytecode_instruction_length(chunk, ip);
        if (length == 0 || ip + length > chunk->count) {
            goto done;
        }
        boundary[ip] = 1;
        if (opcode == FREYA_OPCODE_DEFER_PUSH) {
            DeferPushInfo *push = &pushes[push_count];
            push->cleanup = -1;
            push->watermark = freya_jit_read_u16(chunk, ip + 1);
            if (prev != SIZE_MAX &&
                (FreyaOpcode)chunk->code[prev] ==
                    FREYA_OPCODE_MAKE_CLOSURE &&
                push->watermark <= caller->max_locals) {
                int32_t cleanup =
                    (int32_t)freya_jit_read_u16(chunk, prev + 1);
                if (cleanup >= 0 &&
                    (size_t)cleanup < program->function_count) {
                    const FreyaCompiledFunction *fn =
                        &program->functions[cleanup];
                    if (freya_jit_read_u16(chunk, prev + 3) ==
                            fn->capture_count &&
                        !fn->is_generator && !fn->is_async &&
                        !fn->is_foreign && !fn->is_native &&
                        fn->arity == 0 && fn->inline_hint >= 0 &&
                        fn->capture_count <=
                            FREYA_JIT_INLINE_MAX_CAPTURES &&
                        fn->chunk.count <=
                            (size_t)FREYA_JIT_INLINE_MAX_CALLEE_BYTES *
                                (fn->inline_hint > 0 ? 4 : 1) &&
                        fn->max_locals <=
                            (size_t)FREYA_JIT_INLINE_MAX_CALLEE_LOCALS *
                                (fn->inline_hint > 0 ? 4 : 1)) {
                        push->cleanup = cleanup;
                    }
                }
            }
            push_at[ip] = (int32_t)push_count;
            push_count++;
        }
        prev = ip;
        ip += length;
    }
    if (push_count == 0) {
        goto done;
    }
    states[0].length = 0;
    worklist[work_count++] = 0;
    while (work_count > 0) {
        size_t offset = worklist[--work_count];
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[offset];
        size_t length =
            freya_bytecode_instruction_length(chunk, offset);
        DeferState transfer = states[offset];
        size_t successors[2];
        size_t successor_count = 0;
        if (transfer.length >= 0 &&
            opcode == FREYA_OPCODE_DEFER_PUSH) {
            if (transfer.length >=
                FREYA_JIT_INLINE_MAX_DEFER_DEPTH) {
                transfer.length = -1;
            } else {
                transfer.stack[transfer.length++] =
                    push_at[offset];
            }
        } else if (opcode == FREYA_OPCODE_DEFER_RUN) {
            size_t count = freya_jit_read_u16(chunk, offset + 1);
            plans[offset].count = 0;
            plans[offset].remaining = count;
            if (transfer.length < 0 ||
                count > (size_t)transfer.length) {
                transfer.length = -1;
            } else {
                size_t steps = 0;
                while (steps < count &&
                       steps < FREYA_JIT_INLINE_MAX_CANDIDATES &&
                       pushes[transfer.stack[transfer.length - 1 -
                                              (int16_t)steps]]
                               .cleanup >= 0) {
                    DeferPushInfo *push =
                        &pushes[transfer.stack[transfer.length - 1 -
                                               (int16_t)steps]];
                    plans[offset].steps[steps].cleanup =
                        push->cleanup;
                    plans[offset].steps[steps].watermark =
                        push->watermark;
                    steps++;
                }
                if (caller_depths == NULL ||
                    caller_depths[offset] < 0 ||
                    caller_depths[offset] > 1 ||
                    (count > 1 && caller_depths[offset] == 1 &&
                     (caller->has_reference_signature ||
                      caller->return_kind > FREYA_TYPE_STRING))) {
                    steps = 0;
                }
                plans[offset].count = steps;
                plans[offset].remaining = count - steps;
                transfer.length -= (int16_t)count;
            }
        }
        if (opcode == FREYA_OPCODE_RETURN) {
            continue;
        }
        if (freya_opcode_is_jump(opcode)) {
            int64_t target = (int64_t)offset + (int64_t)length +
                             freya_jit_read_i32(chunk, offset + 1);
            if (target >= 0 && target < (int64_t)chunk->count &&
                boundary[target]) {
                successors[successor_count++] = (size_t)target;
            }
        }
        if (opcode != FREYA_OPCODE_JUMP &&
            offset + length < chunk->count) {
            successors[successor_count++] = offset + length;
        }
        for (i = 0; i < successor_count; i++) {
            size_t successor = successors[i];
            DeferState *state = &states[successor];
            if (state->length == -2) {
                *state = transfer;
                worklist[work_count++] = successor;
            } else if (state->length >= 0 &&
                       (transfer.length < 0 ||
                        transfer.length != state->length ||
                        memcmp(transfer.stack, state->stack,
                               (size_t)state->length *
                                   sizeof *state->stack) != 0)) {
                state->length = -1;
                plans[successor].count = 0;
                worklist[work_count++] = successor;
            }
        }
    }
    for (i = 0; i < chunk->count; i++) {
        if (plans[i].count > 0) {
            any = 1;
            break;
        }
    }
done:
    free(pushes);
    free(push_at);
    free(boundary);
    free(states);
    free(worklist);
    if (!any) {
        free(plans);
        return NULL;
    }
    return plans;
}

static int inline_callees(const FreyaCompiledProgram *program,
                          size_t function_index,
                          size_t caller_max_stack, int general,
                          const int32_t *caller_depths,
                          const size_t *chain, size_t chain_len,
                          size_t *work, FreyaJitInlined *out) {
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
    /* Spliceable sites in this chunk, counted before the
       transform so a guarded chain can share the total
       spliced-byte budget fairly with the sites after it
       instead of spending it in program order. */
    size_t splice_sites_total = 0;
    size_t splice_sites_seen = 0;
    size_t guarded_sites_total = 0;
    size_t guarded_sites_seen = 0;
    /* A borrowed dynamic splice needs no deferred cleanup
       in any frame of the splice chain; see the header. */
    int borrow_chain_clean = general;
    /* Deferred cleanup splice plans by DEFER_RUN offset,
       or NULL when no run in this chunk splices: the
       abstract defer stack proof in defer_run_plans names
       the eligible cleanups each run pops, and the
       generated sequence releases each watermark's locals,
       discards each record binding its inline captures (or
       its closure through the guarded splice) in reverse
       registration order, so no cleanup pays a frame. Any
       other defer shape keeps the segment record run. */
    DeferRunPlan *defer_plans = NULL;
    /* Proven-local cleanup registration (defer_register_site):
       jump targets in this chunk, whether the splice chain
       is synchronous throughout, and the previous ordinary
       instruction the loop copied, so a MAKE_CLOSURE and
       the DEFER_PUSH right after it flag as one
       registration. A generator or asynchronous frame in
       the chain keeps the closure registration: such a
       body never transforms, and a defer body never
       splices into one, so its cleanups keep the
       suspended-frame registration they already had. */
    uint8_t *jump_target = NULL;
    int defer_register_ok = 0;
    size_t prev_ordinary_ip = SIZE_MAX;
    size_t prev_ordinary_emit = SIZE_MAX;
    int32_t prev_ordinary_depth = -1;
    FreyaJitCandidates candidates;
    memset(&candidates, 0, sizeof candidates);
    memset(out, 0, sizeof *out);
    memset(&builder, 0, sizeof builder);
    if (*work == 0) {
        return 0; /* transform work budget spent */
    }
    (*work)--;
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
        size_t link;
        (void)freya_jit_closure_candidates(
            program, function_index, caller_max_stack,
            caller_depths, &candidates);
        for (link = 0; link < chain_len; link++) {
            if (chain[link] >= program->function_count ||
                chunk_has_defer(
                    &program->functions[chain[link]].chunk)) {
                borrow_chain_clean = 0;
            }
        }
        defer_plans = defer_run_plans(program, caller,
                                      caller_depths, chain,
                                      chain_len);
        defer_register_ok = !caller->is_generator &&
                            !caller->is_async &&
                            caller->max_locals <= 65534 &&
                            chunk->count > 0;
        for (link = 0; defer_register_ok && link < chain_len;
             link++) {
            if (chain[link] >= program->function_count ||
                program->functions[chain[link]].is_generator ||
                program->functions[chain[link]].is_async) {
                defer_register_ok = 0;
            }
        }
        if (defer_register_ok) {
            size_t scan = 0;
            jump_target = (uint8_t *)calloc(chunk->count, 1);
            if (jump_target == NULL) {
                defer_register_ok = 0;
            }
            while (defer_register_ok && scan < chunk->count) {
                FreyaOpcode scan_opcode =
                    (FreyaOpcode)chunk->code[scan];
                size_t scan_length =
                    freya_bytecode_instruction_length(chunk,
                                                      scan);
                if (scan_length == 0 ||
                    scan + scan_length > chunk->count) {
                    defer_register_ok = 0;
                    break;
                }
                if (freya_opcode_is_jump(scan_opcode)) {
                    int64_t target =
                        (int64_t)scan + (int64_t)scan_length +
                        freya_jit_read_i32(chunk, scan + 1);
                    if (target >= 0 &&
                        target < (int64_t)chunk->count) {
                        jump_target[target] = 1;
                    }
                }
                scan += scan_length;
            }
        }
        /* Count the sites the loop below can splice, with
           the same candidate and depth conditions, so the
           budget share of a guarded chain knows how many
           guarded sites share the budget with it and how
           many spliceable sites follow it. */
        {
            size_t scan = 0;
            while (scan < chunk->count) {
                FreyaOpcode scan_opcode =
                    (FreyaOpcode)chunk->code[scan];
                size_t scan_length =
                    freya_bytecode_instruction_length(chunk,
                                                      scan);
                int32_t scan_depth = caller_depths != NULL
                                         ? caller_depths[scan]
                                         : -1;
                if (scan_length == 0) {
                    break;
                }
                if (scan + scan_length < chunk->count &&
                    (scan_opcode == FREYA_OPCODE_CALL ||
                     scan_opcode == FREYA_OPCODE_CALL_METHOD)) {
                    splice_sites_total++;
                } else if (defer_plans != NULL &&
                           defer_plans[scan].count > 0 &&
                           scan + scan_length < chunk->count &&
                           scan_opcode ==
                               FREYA_OPCODE_DEFER_RUN) {
                    splice_sites_total++;
                    guarded_sites_total++;
                } else if (
                    scan + scan_length < chunk->count &&
                    scan_opcode == FREYA_OPCODE_CALL_CORE_METHOD &&
                    core_map_site(program, chunk, scan,
                                  scan_length, scan_depth,
                                  caller->max_locals)) {
                    /* A rewritten map or and_then site
                       shares the budget whether or not a
                       callback candidate splices behind
                       its branch; it is a guarded site
                       only when provenance named one. */
                    splice_sites_total++;
                    if (candidates.closure[0] != NULL &&
                        candidates.closure[0][scan] >= 0) {
                        guarded_sites_total++;
                    }
                } else if (
                    scan + scan_length < chunk->count &&
                    ((scan_opcode == FREYA_OPCODE_CALL_VALUE &&
                      candidates.closure[0] != NULL &&
                      candidates.closure[0][scan] >= 0 &&
                      scan_depth >
                          freya_jit_read_u16(chunk, scan + 1)) ||
                     (scan_opcode == FREYA_OPCODE_CALL_DYNAMIC &&
                      candidates.dynamic[0] != NULL &&
                      candidates.dynamic[0][scan] >= 0 &&
                      scan_depth >
                          freya_jit_read_u16(chunk, scan + 3)))) {
                    splice_sites_total++;
                    guarded_sites_total++;
                }
                scan += scan_length;
            }
        }
    }

    while (ip < chunk->count) {
        FreyaOpcode opcode = (FreyaOpcode)chunk->code[ip];
        size_t length = freya_bytecode_instruction_length(chunk, ip);
        int32_t depth =
            caller_depths != NULL ? caller_depths[ip] : -1;
        if (general && ip + length < chunk->count &&
            (opcode == FREYA_OPCODE_CALL ||
             opcode == FREYA_OPCODE_CALL_METHOD ||
             (defer_plans != NULL &&
              defer_plans[ip].count > 0 &&
              opcode == FREYA_OPCODE_DEFER_RUN) ||
             (opcode == FREYA_OPCODE_CALL_CORE_METHOD &&
              core_map_site(program, chunk, ip, length, depth,
                            caller->max_locals)) ||
             (opcode == FREYA_OPCODE_CALL_VALUE &&
              candidates.closure[0] != NULL &&
              candidates.closure[0][ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 1)) ||
             (opcode == FREYA_OPCODE_CALL_DYNAMIC &&
              candidates.dynamic[0] != NULL &&
              candidates.dynamic[0][ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 3)))) {
            splice_sites_seen++;
            if (opcode == FREYA_OPCODE_CALL_VALUE ||
                opcode == FREYA_OPCODE_CALL_DYNAMIC ||
                (defer_plans != NULL &&
                 defer_plans[ip].count > 0 &&
                 opcode == FREYA_OPCODE_DEFER_RUN) ||
                (opcode == FREYA_OPCODE_CALL_CORE_METHOD &&
                 candidates.closure[0] != NULL &&
                 candidates.closure[0][ip] >= 0)) {
                guarded_sites_seen++;
            }
        }
        if ((opcode == FREYA_OPCODE_CALL ||
             (opcode == FREYA_OPCODE_CALL_METHOD && general) ||
             (opcode == FREYA_OPCODE_CALL_CORE_METHOD && general &&
              core_map_site(program, chunk, ip, length, depth,
                            caller->max_locals) &&
              inlined_bytes +
                      FREYA_JIT_CORE_MAP_SEQUENCE_BYTES <=
                  FREYA_JIT_INLINE_MAX_TOTAL_BYTES) ||
             (opcode == FREYA_OPCODE_CALL_VALUE && general &&
              candidates.closure[0] != NULL &&
              candidates.closure[0][ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 1)) ||
             (opcode == FREYA_OPCODE_CALL_DYNAMIC && general &&
              candidates.dynamic[0] != NULL &&
              candidates.dynamic[0][ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 3)) ||
             (opcode == FREYA_OPCODE_DEFER_RUN && general &&
              defer_plans != NULL &&
              defer_plans[ip].count > 0)) &&
            ip + length < chunk->count &&
            inlined_bytes < FREYA_JIT_INLINE_MAX_TOTAL_BYTES) {
            int is_core_map =
                opcode == FREYA_OPCODE_CALL_CORE_METHOD;
            int is_defer_run =
                opcode == FREYA_OPCODE_DEFER_RUN;
            int is_closure = opcode == FREYA_OPCODE_CALL_VALUE ||
                             is_core_map || is_defer_run;
            int is_dynamic =
                opcode == FREYA_OPCODE_CALL_DYNAMIC;
            int is_guarded = is_closure || is_dynamic;
            int dynamic_mutable =
                is_dynamic && chunk->code[ip + 5] != 0;
            uint16_t argc =
                is_core_map ? 1
                : is_defer_run
                    ? 0
                    : freya_jit_read_u16(
                          chunk, ip + (is_closure ? 1 : 3));
            /* The operand depth at the DEFER_RUN itself;
               the generated sequence loads each discarded
               closure above the operand the run preserves,
               so the splice site below sees one more
               operand, and each cleanup result pops back
               to the run depth for the next cleanup. */
            int32_t run_depth = depth;
            const DeferRunPlan *defer_plan =
                is_defer_run ? &defer_plans[ip] : NULL;
            int defer_first = 1;
            if (is_defer_run && depth >= 0) {
                depth++;
            }
            CoreMapSite core_map;
            memset(&core_map, 0, sizeof core_map);
            /* A guarded site splices up to
               FREYA_JIT_INLINE_MAX_CANDIDATES candidates
               behind chained guards, most frequent filling
               first (provenance counts the filling sites):
               each guard miss lands on the next
               flagged instruction with the operand stack
               untouched, a jump after each exit but the
               last named candidate's skips the remaining
               splices, and only the last emitted
               candidate's miss takes the shared helper.
               A candidate whose plan fails - too large,
               past a bound - is skipped, and the chain
               links the emitted candidates around it.
               Every body counts against the same total
               spliced-byte budget, so eight candidates at
               one site cannot grow the caller past the
               bound one candidate already had. A guarded
               chain also shares that budget fairly: its
               share is the remaining budget divided by
               the guarded sites from this one on, unused
               share rolling forward to the next guarded
               site, and a reserve of one ordinary callee
               per spliceable site after it, at most half
               the remaining budget, stays for those sites,
               so one wide chain cannot starve a later
               site of every splice. The share never drops
               below one ordinary callee while budget
               remains, so a site can always splice its
               first candidate. A direct or method site
               has one candidate and keeps the remaining
               budget, less a reserve of one ordinary
               callee and one map sequence per guarded
               site after it: a crowd of small direct
               callees ahead of a guarded site - each now
               spliceable where a core method once kept it
               in its own frame - must not spend the whole
               budget in program order and leave the
               guarded site the helper on every trip. */
            int32_t candidate_list
                [FREYA_JIT_INLINE_MAX_CANDIDATES];
            size_t candidate_count = 0;
            size_t candidate_at;
            size_t emitted = 0;
            size_t site_budget =
                FREYA_JIT_INLINE_MAX_TOTAL_BYTES - inlined_bytes;
            size_t site_used =
                is_core_map ? FREYA_JIT_CORE_MAP_SEQUENCE_BYTES
                            : 0;
            if (is_defer_run) {
                size_t step;
                /* The segment run that may take the rest
                   of the batch counts against the budget
                   with the generated sequences. */
                site_used = 3;
                for (step = 0; step < defer_plan->count;
                     step++) {
                    site_used +=
                        3 * (caller->max_locals -
                             defer_plan->steps[step].watermark) +
                        10;
                }
            }
            if (is_guarded) {
                size_t remaining = site_budget;
                size_t guarded_remaining =
                    guarded_sites_seen < guarded_sites_total
                        ? guarded_sites_total -
                              guarded_sites_seen + 1
                        : 1;
                size_t later_sites =
                    splice_sites_seen < splice_sites_total
                        ? splice_sites_total - splice_sites_seen
                        : 0;
                size_t fair_share =
                    (remaining + guarded_remaining - 1) /
                    guarded_remaining;
                size_t reserve =
                    later_sites *
                    FREYA_JIT_INLINE_MAX_CALLEE_BYTES;
                if (reserve > remaining / 2) {
                    reserve = remaining / 2;
                }
                site_budget = fair_share;
                if (site_budget > remaining - reserve) {
                    site_budget = remaining - reserve;
                }
                if (site_budget <
                        FREYA_JIT_INLINE_MAX_CALLEE_BYTES &&
                    site_budget < remaining) {
                    site_budget =
                        remaining <
                                FREYA_JIT_INLINE_MAX_CALLEE_BYTES
                            ? remaining
                            : FREYA_JIT_INLINE_MAX_CALLEE_BYTES;
                }
            } else if (guarded_sites_total >
                       guarded_sites_seen) {
                size_t reserve =
                    (guarded_sites_total -
                     guarded_sites_seen) *
                    (FREYA_JIT_INLINE_MAX_CALLEE_BYTES +
                     FREYA_JIT_CORE_MAP_SEQUENCE_BYTES);
                site_budget = reserve >= site_budget
                                  ? 0
                                  : site_budget - reserve;
            }
            size_t previous_flagged = SIZE_MAX;
            size_t skip_jumps[FREYA_JIT_INLINE_MAX_CANDIDATES];
            size_t skip_count = 0;
            if (is_defer_run) {
                /* The candidates are the batch itself, in
                   pop order, spliced one after another; a
                   guard miss calls that cleanup through the
                   shared helper and the sequence continues
                   with the next cleanup, and a plan failure
                   stops the sequence so the segment run
                   below takes the rest of the batch in
                   registration order. */
                size_t step;
                for (step = 0; step < defer_plan->count;
                     step++) {
                    candidate_list[candidate_count++] =
                        defer_plan->steps[step].cleanup;
                }
            } else if (is_guarded &&
                       !(is_core_map &&
                         candidates.closure[0] == NULL)) {
                size_t k;
                for (k = 0;
                     k < FREYA_JIT_INLINE_MAX_CANDIDATES; k++) {
                    int32_t named =
                        is_closure ? candidates.closure[k][ip]
                                   : candidates.dynamic[k][ip];
                    size_t seen;
                    if (named < 0) {
                        continue;
                    }
                    for (seen = 0; seen < candidate_count;
                         seen++) {
                        if (candidate_list[seen] == named) {
                            break;
                        }
                    }
                    if (seen == candidate_count) {
                        candidate_list[candidate_count++] =
                            named;
                    }
                }
            } else if (!is_guarded) {
                candidate_list[candidate_count++] =
                    freya_jit_read_u16(chunk, ip + 1);
            }
            if (is_core_map &&
                !core_map_prefix(&builder, chunk, ip, length,
                                 function_index, depth,
                                 caller->max_locals, &core_map)) {
                goto fail;
            }
            for (candidate_at = 0; candidate_at < candidate_count;
                 candidate_at++) {
            uint16_t callee_index =
                (uint16_t)candidate_list[candidate_at];
            CalleePlan plan;
            if (!(is_dynamic &&
                  callee_index < program->function_count &&
                  program->functions[callee_index]
                      .has_reference_signature) &&
                callee_plan(
                    program, callee_index,
                    (uint16_t)(argc + (is_dynamic ? 1 : 0)),
                    general, is_closure, is_guarded, chain,
                    chain_len,
                    site_budget > site_used
                        ? site_budget - site_used
                        : 0,
                    work, &plan)) {
                const FreyaCompiledFunction *callee =
                    &program->functions[callee_index];
                /* The body to splice: the callee chunk, or
                   its own inlined transform when nested. */
                const FreyaChunk *callee_chunk =
                    plan.has_nested ? &plan.nested.chunk
                                    : &callee->chunk;
                /* A map or and_then callback binds past
                   the receiver and callback scratch locals,
                   so its body cannot name them. A deferred
                   cleanup binds past the scratch local its
                   discard site names. */
                size_t base = caller->max_locals +
                              (is_core_map ? 2
                               : is_defer_run ? 1
                                              : 0);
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
                              (is_guarded ? 1 : 0);
                size_t flagged_offset = 0;
                /* Method writeback slot in the caller, or
                   0xFFFF when self does not copy back. */
                uint16_t writeback =
                    opcode == FREYA_OPCODE_CALL_METHOD
                        ? freya_jit_read_u16(chunk, ip + 5)
                        : 0xFFFFu;
                /* Borrowed self: a mutable dynamic leaf
                   under the header proof moves the concrete
                   value instead of retaining a copy. */
                const FreyaIrStructDecl *borrow_decl =
                    dynamic_mutable && borrow_chain_clean &&
                            !plan.has_nested
                        ? borrow_struct_decl(program, callee)
                        : NULL;
                /* The borrow tag encodes the self slot in
                   its low bits; the rebased slot in the
                   outermost frame stays below the bound
                   when every chain frame's locals do. */
                size_t borrow_bound = base;
                {
                    size_t link;
                    for (link = 0; link < chain_len; link++) {
                        if (chain[link] <
                            program->function_count) {
                            borrow_bound +=
                                program->functions[chain[link]]
                                    .max_locals;
                        }
                    }
                }
                int borrow =
                    borrow_decl != NULL &&
                    borrow_bound + plan.locals +
                            FREYA_JIT_BORROW_MAX_HEAP_FIELDS <
                        65536 &&
                    dynamic_borrow_leaf(program, borrow_decl,
                                        &callee->chunk);
                /* Heap field snapshot slots between self and
                   the shifted callee locals; zero outside a
                   borrowed splice, so every other splice
                   layout is unchanged. */
                size_t snapshot_count =
                    borrow ? freya_jit_borrow_snapshot_count(
                                 borrow_decl)
                           : 0;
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
                        callee_plan_free(&plan);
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
                            plan.has_nested
                                ? plan.nested.constant_ptrs[ci]
                                : &callee_chunk->constants[ci];
                    }
                }
                constant_count += callee_chunk->constant_count;
                if (const_base + callee_chunk->constant_count >
                    65536) {
                    callee_plan_free(&plan);
                    goto fail;
                }
                offset_map = (size_t *)malloc(
                    (callee_chunk->count + 1) * sizeof *offset_map);
                if (offset_map == NULL) {
                    callee_plan_free(&plan);
                    goto fail;
                }
                /* The flagged call: drain and depth check
                   only at a direct site; at a closure site
                   the guard, argument and capture binding,
                   and closure release as well, with the
                   shared helper on a guard miss. A map or
                   and_then callback call is generated, not
                   an original caller instruction: its
                   bytes are the CALL_VALUE of one argument
                   the prefix loaded, attributed to the
                   core-method site, and the flagged entry
                   before the prefix is the caller
                   instruction the entry map and jump
                   relocation key on. A deferred cleanup run
                   is generated the same way: the prefix
                   releases the watermark locals in reverse
                   order and discards the record
                   (inline_check 13), binding an inline
                   record's captures straight into the
                   cleanup locals and landing past the
                   flagged call, or putting a closure
                   record's closure on the operand stack for
                   the guarded splice, whose guard miss
                   calls it through the shared helper
                   exactly as the record run would.
                   The first prefix instruction is the caller
                   instruction jumps to the DEFER_RUN land
                   on. */
                if (is_defer_run) {
                    size_t slot = caller->max_locals;
                    uint16_t watermark =
                        defer_plan->steps[candidate_at].watermark;
                    while (slot > watermark) {
                        uint8_t release[3];
                        size_t at = builder.count;
                        slot--;
                        release[0] =
                            (uint8_t)FREYA_OPCODE_RELEASE_LOCAL;
                        release[1] = (uint8_t)(slot & 0xff);
                        release[2] = (uint8_t)(slot >> 8);
                        if (!builder_emit(
                                &builder, release, 3,
                                (uint32_t)function_index,
                                (uint32_t)ip, run_depth)) {
                            free(offset_map);
                            callee_plan_free(&plan);
                            goto fail;
                        }
                        if (defer_first) {
                            builder.caller_insn[at] = 1;
                            defer_first = 0;
                        }
                    }
                    {
                        uint8_t discard[3];
                        size_t at = builder.count;
                        discard[0] =
                            (uint8_t)FREYA_OPCODE_DEFER_RUN;
                        discard[1] = 1;
                        discard[2] = 0;
                        if (!builder_emit(
                                &builder, discard, 3,
                                (uint32_t)function_index,
                                (uint32_t)ip, run_depth)) {
                            free(offset_map);
                            callee_plan_free(&plan);
                            goto fail;
                        }
                        if (defer_first) {
                            builder.caller_insn[at] = 1;
                            defer_first = 0;
                        }
                        /* The discard site names the cleanup
                           locals the inline captures bind
                           into (past the scratch local), the
                           cleanup and its capture count for
                           the record form check, and whether
                           the body counts in the shared
                           depth, exactly as the flagged call
                           site below records them. */
                        builder.inline_check[at] = 13;
                        builder.sites[at].candidate =
                            (int32_t)callee_index;
                        builder.sites[at].captures =
                            (uint32_t)callee->capture_count;
                        builder.sites[at].base =
                            (uint32_t)(caller->max_locals + 1);
                        builder.sites[at].nested =
                            plan.has_nested ||
                                    chunk_has_defer(
                                        callee_chunk)
                                ? 1
                                : 0;
                    }
                }
                flagged_offset = builder.count;
                if (is_core_map || is_defer_run) {
                    uint8_t call[3];
                    call[0] = (uint8_t)FREYA_OPCODE_CALL_VALUE;
                    call[1] = is_core_map ? 1 : 0;
                    call[2] = 0;
                    if (!builder_emit(
                            &builder, call, 3,
                            (uint32_t)function_index,
                            (uint32_t)ip, depth)) {
                        free(offset_map);
                        callee_plan_free(&plan);
                        goto fail;
                    }
                } else if (!builder_emit(
                               &builder, chunk->code + ip, length,
                               (uint32_t)function_index,
                               (uint32_t)ip, depth)) {
                    free(offset_map);
                    callee_plan_free(&plan);
                    goto fail;
                }
                builder.caller_insn[flagged_offset] =
                    is_core_map || is_defer_run ? 0 : 1;
                builder.inline_check[flagged_offset] =
                    is_closure ? 2
                               : is_dynamic
                                     ? (borrow ? 8
                                               : dynamic_mutable
                                                     ? 4
                                                     : 3)
                                     : 1;
                if (borrow) {
                    builder.sites[flagged_offset].borrow_decl =
                        borrow_decl;
                }
                /* A defer body counts in the shared depth
                   like a nested body even when it is a leaf:
                   its cleanup call enters at the callee
                   depth, so the recursion limit sees the
                   frame the splice replaced. */
                builder.sites[flagged_offset].nested =
                    plan.has_nested ||
                            (general &&
                             chunk_has_defer(callee_chunk))
                        ? 1
                        : 0;
                if (is_guarded) {
                    builder.sites[flagged_offset].candidate =
                        callee_index;
                    builder.sites[flagged_offset].captures =
                        is_closure
                            ? (uint32_t)callee->capture_count
                            : 0;
                    builder.sites[flagged_offset].base =
                        (uint32_t)base;
                    /* A mutable-self dynamic splice keeps the
                       dynamic value in one extra inline local
                       past the callee locals (and past the
                       heap field snapshots of a borrowed
                       splice), so the exit can write self
                       back into it. */
                    builder.sites[flagged_offset].aux =
                        dynamic_mutable
                            ? (uint32_t)(plan.locals +
                                         snapshot_count)
                            : 0;
                }
                /* Store arguments into the inline locals, top of
                   stack last argument first. The inline slots
                   are void here (fresh frame, or released at
                   the previous splice exit), so the ordinary
                   store cannot write through a stale reference
                   cell. */
                for (i = is_guarded ? 0 : argc; i-- > 0;) {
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
                    uint16_t slot = (uint16_t)(
                        base + snapshot_count + i);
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
                        stack_base < 0 || plan.depths == NULL ||
                                plan.depths[cip] < 0
                            ? -1
                            : stack_base + plan.depths[cip];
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
                           name a callee local at operand one.
                           A borrowed splice keeps self at the
                           base and shifts every later callee
                           local past the heap field snapshot
                           slots. */
                        uint16_t local = freya_jit_read_u16(
                            callee_chunk, cip + 1);
                        uint16_t slot = (uint16_t)(
                            base + local +
                            (local == 0 ? 0 : snapshot_count));
                        bytes[1] = (uint8_t)(slot & 0xff);
                        bytes[2] = (uint8_t)(slot >> 8);
                    } else if (cop == FREYA_OPCODE_DEFER_PUSH &&
                               general) {
                        /* The watermark names the first callee
                           local declared after registration;
                           rebased into the inline locals it
                           names the same slot in the caller
                           frame. A nested body's watermark
                           already names its segment slot in
                           the nested frame, and the same shift
                           lands it in the merged frame. */
                        uint16_t watermark = (uint16_t)(
                            base + freya_jit_read_u16(
                                       callee_chunk, cip + 1));
                        bytes[1] = (uint8_t)(watermark & 0xff);
                        bytes[2] = (uint8_t)(watermark >> 8);
                    } else if (cop ==
                               FREYA_OPCODE_CALL_CORE_METHOD) {
                        /* The writeback slot names a callee
                           local, in a leaf body and in a
                           nested body alike (a nested body's
                           own splice already rebased it into
                           the nested frame): shift it like
                           the local operands above, past the
                           heap field snapshots of a borrowed
                           splice for every slot but self.
                           A map or and_then site carries no
                           writeback and copies unchanged. */
                        uint16_t writeback_slot =
                            freya_jit_read_u16(callee_chunk,
                                               cip + 5);
                        if (writeback_slot != 0xFFFFu) {
                            writeback_slot = (uint16_t)(
                                base + writeback_slot +
                                (writeback_slot == 0
                                     ? 0
                                     : snapshot_count));
                            bytes[5] =
                                (uint8_t)(writeback_slot & 0xff);
                            bytes[6] =
                                (uint8_t)(writeback_slot >> 8);
                        }
                    } else if (cop == FREYA_OPCODE_CALL_METHOD &&
                               plan.has_nested) {
                        /* A flagged method splice inside the
                           nested body: its writeback slot names
                           a callee local, shifted like the
                           exit store the transform generated. */
                        uint16_t writeback_slot =
                            freya_jit_read_u16(callee_chunk,
                                               cip + 5);
                        if (writeback_slot != 0xFFFFu) {
                            writeback_slot =
                                (uint16_t)(base + writeback_slot);
                            bytes[5] =
                                (uint8_t)(writeback_slot & 0xff);
                            bytes[6] =
                                (uint8_t)(writeback_slot >> 8);
                        }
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
                    {
                        size_t emit_offset = builder.count;
                        if (!builder_emit(
                                &builder, bytes, emit_len,
                                plan.has_nested
                                    ? plan.nested
                                          .error_function[cip]
                                    : (uint32_t)callee_index,
                                plan.has_nested
                                    ? plan.nested.error_offset[cip]
                                    : (uint32_t)cip,
                                body_depth)) {
                            failed = 1;
                        } else if (plan.has_nested) {
                            /* Carry the nested splice marks
                               into the merged chunk, rebased:
                               locals by the splice base, the
                               guard-miss landing through the
                               offset map. */
                            FreyaJitInlineSite site =
                                plan.nested.sites[cip];
                            builder.inline_check[emit_offset] =
                                plan.nested.inline_check[cip];
                            if (site.candidate >= 0 ||
                                site.nested ||
                                plan.nested.inline_check[cip] ==
                                    5 ||
                                plan.nested.inline_check[cip] ==
                                    10 ||
                                plan.nested.inline_check[cip] ==
                                    12 ||
                                plan.nested.inline_check[cip] ==
                                    13) {
                                site.base += (uint32_t)base;
                                if (site.end_offset != 0) {
                                    site.end_offset =
                                        (uint32_t)offset_map
                                            [site.end_offset];
                                }
                                if (site.miss_offset != 0) {
                                    site.miss_offset =
                                        (uint32_t)offset_map
                                            [site.miss_offset];
                                }
                                builder.sites[emit_offset] = site;
                            }
                        }
                        if (!failed && general &&
                            cop == FREYA_OPCODE_DEFER_PUSH &&
                            builder.inline_check[emit_offset] !=
                                12 &&
                            builder.inline_check[emit_offset] !=
                                15) {
                            /* Flag the push with its segment:
                               the inline base and the callee
                               locals count bound the locals
                               the record releases before the
                               cleanup. A nested body's own
                               push reaches here unflagged (its
                               transform copied it as a caller
                               instruction) and takes the same
                               segment; an inner splice's push
                               already carries its flag and
                               rebased site above, and a
                               proven-local registration's push
                               (15) already registered at its
                               flagged creation, whose site the
                               carry above rebased. */
                            builder.inline_check[emit_offset] = 12;
                            builder.sites[emit_offset].base =
                                (uint32_t)base;
                            builder.sites[emit_offset].aux =
                                (uint32_t)callee->max_locals;
                        }
                    }
                    free(bytes);
                    cip += clen;
                }
                free(offset_map);
                if (failed) {
                    callee_plan_free(&plan);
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
                        callee_plan_free(&plan);
                        goto fail;
                    }
                }
                if (dynamic_mutable) {
                    /* Flagged exit: write self back into the
                       dynamic value the entry kept, before
                       the callee locals release, exactly as
                       the RETURN handler orders it. A guard
                       miss jumps past this and the releases,
                       because the shared helper already wrote
                       back. */
                    size_t exit_offset = builder.count;
                    if (!builder_emit(&builder, chunk->code + ip,
                                      length,
                                      (uint32_t)function_index,
                                      (uint32_t)ip,
                                      stack_base < 0
                                          ? -1
                                          : stack_base + 1)) {
                        callee_plan_free(&plan);
                        goto fail;
                    }
                    builder.inline_check[exit_offset] =
                        borrow ? 9 : 5;
                    if (borrow) {
                        builder.sites[exit_offset].borrow_decl =
                            borrow_decl;
                    }
                    builder.sites[exit_offset].candidate =
                        callee_index;
                    builder.sites[exit_offset].base =
                        (uint32_t)base;
                    builder.sites[exit_offset].aux =
                        (uint32_t)(plan.locals + snapshot_count);
                }
                if (general) {
                    /* Newest local first, as the compiler's
                       own scope releases run. A nested body
                       releases its whole transformed locals,
                       inner inline area included, restoring
                       the void inline area the next splice
                       binds into. A borrowed splice releases
                       its snapshot slots here too; the exit
                       already released and voided them, so
                       each is a void-slot check, and the
                       range restores the void inline area. */
                    i = plan.locals + snapshot_count;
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
                            callee_plan_free(&plan);
                            goto fail;
                        }
                    }
                }
                if (builder.sites[flagged_offset].nested) {
                    /* Restore the call depth the flagged
                       entry incremented for the nested or
                       defer body. A guard miss lands past
                       this byte, at the end offset recorded
                       below. */
                    uint8_t dec = (uint8_t)FREYA_OPCODE_VOID;
                    size_t dec_offset = builder.count;
                    if (!builder_emit(
                            &builder, &dec, 1,
                            (uint32_t)function_index, (uint32_t)ip,
                            stack_base < 0 ? -1
                                           : stack_base + 1)) {
                        callee_plan_free(&plan);
                        goto fail;
                    }
                    builder.inline_check[dec_offset] = 6;
                }
                if (is_guarded) {
                    builder.sites[flagged_offset].end_offset =
                        (uint32_t)builder.count;
                }
                if (is_defer_run) {
                    /* Both the spliced cleanup and a guard
                       miss helper call land here with the
                       cleanup result above the operands the
                       batch preserved. Drop it and release
                       the scratch local, restoring the
                       run depth and the inline area
                       invariant before the next cleanup. */
                    uint8_t pop[1];
                    uint8_t release[3];
                    pop[0] = (uint8_t)FREYA_OPCODE_POP;
                    if (!builder_emit(&builder, pop, 1,
                                      (uint32_t)function_index,
                                      (uint32_t)ip, depth)) {
                        callee_plan_free(&plan);
                        goto fail;
                    }
                    release[0] =
                        (uint8_t)FREYA_OPCODE_RELEASE_LOCAL;
                    release[1] =
                        (uint8_t)(caller->max_locals & 0xff);
                    release[2] =
                        (uint8_t)(caller->max_locals >> 8);
                    if (!builder_emit(&builder, release, 3,
                                      (uint32_t)function_index,
                                      (uint32_t)ip, run_depth)) {
                        callee_plan_free(&plan);
                        goto fail;
                    }
                }
                if ((is_core_map ? 2
                     : is_defer_run ? 1
                                    : 0) +
                        plan.locals + snapshot_count +
                        (dynamic_mutable ? 1 : 0) >
                    inline_locals) {
                    inline_locals =
                        (is_core_map ? 2
                         : is_defer_run ? 1
                                        : 0) +
                        plan.locals + snapshot_count +
                        (dynamic_mutable ? 1 : 0);
                }
                if (plan.max_stack > argc &&
                    plan.max_stack - argc > inline_stack_extra) {
                    inline_stack_extra = plan.max_stack - argc;
                }
                if (dynamic_mutable && inline_stack_extra < 1) {
                    /* The exit take writes self into one
                       scratch slot above the result. */
                    inline_stack_extra = 1;
                }
                inlined_bytes += plan.bytes;
                site_used += plan.bytes;
                callee_plan_free(&plan);
                sites++;
                emitted++;
                if (!is_defer_run) {
                    if (previous_flagged != SIZE_MAX) {
                        builder.sites[previous_flagged]
                            .miss_offset =
                            (uint32_t)flagged_offset;
                    }
                    previous_flagged = flagged_offset;
                }
                if (!is_defer_run &&
                    candidate_at + 1 < candidate_count) {
                    /* Skip the remaining splices on this
                       candidate's exit path. inline_check 7
                       keeps the caller-jump relocation pass
                       from claiming this generated jump.
                       When every later candidate's plan
                       fails, the jump simply lands past
                       this splice, where the guard-miss
                       helper result also lands. */
                    uint8_t jump[5] = {
                        (uint8_t)FREYA_OPCODE_JUMP, 0, 0, 0, 0};
                    size_t skip_jump = builder.count;
                    if (!builder_emit(
                            &builder, jump, 5,
                            (uint32_t)function_index, (uint32_t)ip,
                            stack_base < 0 ? -1
                                           : stack_base + 1)) {
                        goto fail;
                    }
                    builder.inline_check[skip_jump] = 7;
                    skip_jumps[skip_count++] = skip_jump;
                }
            } else if (is_defer_run) {
                break;
            }
            }
            {
                size_t k;
                for (k = 0; k < skip_count; k++) {
                    int32_t rel = (int32_t)(
                        builder.count - (skip_jumps[k] + 5));
                    memcpy(builder.code + skip_jumps[k] + 1,
                           &rel, 4);
                }
            }
            if (is_core_map) {
                /* The skip jumps land here, at the wrap,
                   exactly where a guard-miss helper result
                   lands. With no candidate spliced, the
                   present path calls the callback through
                   the shared CALL_VALUE helper, which
                   packages an async or generator callback
                   and enters a foreign or unknown one
                   exactly as the core method's synchronous
                   call did; the branch, wrap, and absent
                   construction still replace the
                   core-method helper. */
                if (emitted == 0) {
                    uint8_t call[3];
                    call[0] = (uint8_t)FREYA_OPCODE_CALL_VALUE;
                    call[1] = 1;
                    call[2] = 0;
                    if (!builder_emit(
                            &builder, call, 3,
                            (uint32_t)function_index,
                            (uint32_t)ip, depth)) {
                        goto fail;
                    }
                    sites++;
                }
                if (!core_map_suffix(&builder, function_index,
                                     ip, &core_map)) {
                    goto fail;
                }
                inlined_bytes +=
                    FREYA_JIT_CORE_MAP_SEQUENCE_BYTES;
                if (inline_locals < 2) {
                    inline_locals = 2;
                }
                ip += length;
                continue;
            }
            if (is_defer_run) {
                /* The rest of the batch - cleanups past the
                   plan bound, an ineligible cleanup below
                   the spliced prefix, or the cleanups a
                   plan failure stopped at - keeps the
                   segment record run at the run depth. A
                   cleanup error in the spliced prefix never
                   reaches here: the remaining records run
                   on the frame error unwind, suppressed
                   under the first outcome. */
                size_t remaining = defer_plan->remaining +
                                   (defer_plan->count - emitted);
                size_t step;
                if (remaining > 0) {
                    uint8_t run[3];
                    size_t at = builder.count;
                    run[0] = (uint8_t)FREYA_OPCODE_DEFER_RUN;
                    run[1] = (uint8_t)(remaining & 0xff);
                    run[2] = (uint8_t)(remaining >> 8);
                    if (!builder_emit(&builder, run, 3,
                                      (uint32_t)function_index,
                                      (uint32_t)ip, run_depth)) {
                        goto fail;
                    }
                    if (defer_first) {
                        builder.caller_insn[at] = 1;
                        defer_first = 0;
                    }
                    inlined_bytes += 3;
                }
                for (step = 0; step < emitted; step++) {
                    inlined_bytes +=
                        3 * (caller->max_locals -
                             defer_plan->steps[step].watermark) +
                        10;
                }
                ip += length;
                continue;
            }
            if (emitted > 0) {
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
        {
            size_t emit_offset = builder.count;
            if (!builder_emit(&builder, chunk->code + ip, length,
                              (uint32_t)function_index,
                              (uint32_t)ip, depth)) {
                goto fail;
            }
            builder.caller_insn[emit_offset] = 1;
            /* A proven-local cleanup registration: the
               MAKE_CLOSURE copied just before this
               DEFER_PUSH flags as the record write and the
               push as already performed, so the cleanup
               allocates no closure and pays no registration
               helper. The site names the segment this
               chunk's locals form; a nested copy rebases
               its base into the merged frame. Counting the
               registration as a site keeps the transform
               when no run in the chunk splices, so a
               segment-run cleanup still registers inline
               and materializes its closure at the run. */
            if (defer_register_ok &&
                opcode == FREYA_OPCODE_DEFER_PUSH &&
                prev_ordinary_ip != SIZE_MAX &&
                prev_ordinary_ip + 5 == ip &&
                (FreyaOpcode)chunk->code[prev_ordinary_ip] ==
                    FREYA_OPCODE_MAKE_CLOSURE &&
                defer_register_site(program, caller,
                                    prev_ordinary_ip, ip,
                                    prev_ordinary_depth,
                                    jump_target)) {
                builder.inline_check[prev_ordinary_emit] = 14;
                builder.sites[prev_ordinary_emit].candidate =
                    (int32_t)freya_jit_read_u16(
                        chunk, prev_ordinary_ip + 1);
                builder.sites[prev_ordinary_emit].captures =
                    freya_jit_read_u16(chunk,
                                       prev_ordinary_ip + 3);
                builder.sites[prev_ordinary_emit].base = 0;
                builder.sites[prev_ordinary_emit].aux =
                    (uint32_t)caller->max_locals;
                builder.inline_check[emit_offset] = 15;
                sites++;
            }
            prev_ordinary_ip = ip;
            prev_ordinary_emit = emit_offset;
            prev_ordinary_depth = depth;
        }
        ip += length;
    }
    freya_jit_candidates_free(&candidates);
    free(defer_plans);
    free(jump_target);
    if (sites == 0) {
        builder_free(&builder);
        free(constants);
        free(constant_ptrs);
        return 0;
    }
    /* Second pass: relocate caller jumps. The builder marked
       every original caller instruction it emitted, ordinary
       copies and flagged calls alike; build the map from
       original caller offset to transformed offset from those
       marks. Generated instructions and spliced body bytes are
       unmarked, including a nested body of the caller function
       itself. The map is also the entry map the general resume
       dispatch uses. */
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
            if (builder.caller_insn[t] &&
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
            if (builder.caller_insn[t] &&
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
    free(builder.caller_insn);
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
    freya_jit_candidates_free(&candidates);
    free(defer_plans);
    free(jump_target);
    builder_free(&builder);
    free(constants);
    free(constant_ptrs);
    return 0;
}

int freya_jit_inline_small_callees(const FreyaCompiledProgram *program,
                                   size_t function_index,
                                   size_t caller_max_stack,
                                   FreyaJitInlined *out) {
    size_t chain[1] = {function_index};
    size_t work = 64;
    return inline_callees(program, function_index, caller_max_stack,
                          0, NULL, chain, 1, &work, out);
}

int freya_jit_inline_general_callees(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths,
    FreyaJitInlined *out) {
    size_t chain[1] = {function_index};
    size_t work = 64;
    return inline_callees(program, function_index, caller_max_stack,
                          1, caller_depths, chain, 1, &work, out);
}
