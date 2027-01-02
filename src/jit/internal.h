#ifndef FREYA_JIT_INTERNAL_H
#define FREYA_JIT_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "jit/emit.h"
#include "freya/jit.h"
#include "freya/bytecode.h"

#define FREYA_JIT_X86_64 (FREYA_JIT_SUPPORTED && FREYA_JIT_ARCH_X86_64)
#define FREYA_JIT_ARM64 (FREYA_JIT_SUPPORTED && FREYA_JIT_ARCH_ARM64)
#if defined(_WIN32)
#define FREYA_JIT_WINDOWS 1
#else
#define FREYA_JIT_WINDOWS 0
#endif

int freya_jit_analyze(const FreyaCompiledProgram *program,
                      size_t function_index, FreyaJitKind *kind_out,
                      size_t *max_stack_out, int32_t *depths);

/* A caller chunk with small leaf callees spliced in; see
   inline.c for the rules and the diagnostic mapping. The
   general-path form also carries the proven operand depth at
   every transformed offset and the entry map from each original
   caller offset to its transformed offset (SIZE_MAX where the
   offset is not an instruction boundary), which the resume
   dispatch uses for on-stack replacement loop heads. Both are
   NULL for the scalar form, whose emitter needs neither. */
/* One guarded splice site, recorded at the flagged
   CALL_VALUE, CALL_DYNAMIC, or map and and_then
   CALL_CORE_METHOD offset in the transformed chunk: the
   candidate callee the guard checks the value
   against, its capture count (closure sites), the inline
   locals base its arguments and captures bind into, and
   the transformed offset just past the splice exit, where
   a guard miss lands after taking the shared helper. A
   mutable-self dynamic site also records aux, the offset
   from base of the extra inline local holding the dynamic
   value for the exit writeback, and the flagged exit
   instruction carries its own site with the same base and
   aux. candidate is -1 at every offset that is not a
   guarded splice site. miss_offset, when nonzero, is the
   next candidate's flagged instruction: a guard miss
   lands there with the operand stack untouched instead
   of taking the shared helper, and only the last
   candidate's miss takes the helper. nested is set at a splice whose
   body itself contains a splice: entering it increments
   the shared call depth for the body, so a nested guard
   check and a nested guard-miss helper see the depth a
   real frame would have, and the exit decrement marked
   inline_check 6 (a VOID byte the emitters turn into the
   decrement alone) restores it; a guard miss lands past
   that decrement, never having incremented. inline_check
   values: 1 direct or method splice, 2 closure splice,
   3 dynamic splice with immutable self, 4 dynamic splice
   with mutable self, 5 dynamic splice exit writeback,
   6 nested splice exit depth decrement, 7 generated skip
   jump past the remaining candidates, 8 dynamic splice
   with a borrowed mutable self (the concrete value moves
   into the inline self slot instead of being retained as
   a copy, under the proof in inline.c), 9 borrowed
   dynamic splice exit, 10 Maybe and Result map and
   and_then core-method splice entry (the operands stay
   on the fallthrough into the generated variant branch;
   a queued finalizer, an active sort-comparator guard, a
   non-enumeration receiver, or a non-function callback
   takes the shared core-method helper and lands at the
   site end_offset, past the generated sequence), 11
   generated finalizer drain check after that sequence (a
   VOID byte the emitters turn into the drain alone, the
   result staying on the operand stack), 12 a spliced
   body's DEFER_PUSH naming its segment in the site, 13 a
   generated deferred-cleanup discard at a DEFER_RUN site
   (the site names the cleanup, its captures, and the
   inline locals they bind into; the emitters pop the top
   record, bind an inline record's captures directly, and
   put a closure record's closure on the operand stack for
   the flagged splice after it), 14 a proven-local cleanup
   registration at its MAKE_CLOSURE (the site names the
   cleanup, its captures, and its segment; the emitters
   write the record with the captures inline instead of
   allocating the closure, taking the shared registration
   helper when a finalizer is queued or the record array
   is full), 15 the DEFER_PUSH that registration already
   performed (the emitters emit nothing; no jump may land
   on it, which the transform proves). A borrowed site
   also records borrow_decl, the concrete structure
   declaration the guard checks the self value against;
   NULL elsewhere. */
/* Deferred-cleanup record layout generated code writes and
   reads directly (the VM record type in vm/internal.h,
   asserted against these offsets in helpers.c): the closure
   value, the segment fields, the inline cleanup index and
   capture count, then the inline captures. The context
   fields naming the record stack sit at 88, 96, 104, and
   112 in FreyaJitContext. */
#define FREYA_JIT_DEFER_RECORD_SIZE 200
#define FREYA_JIT_DEFER_WATERMARK_OFFSET 32
#define FREYA_JIT_DEFER_LOCALS_END_OFFSET 40
#define FREYA_JIT_DEFER_OPERAND_BASE_OFFSET 48
#define FREYA_JIT_DEFER_OWNER_OFFSET 56
#define FREYA_JIT_DEFER_CLEANUP_OFFSET 64
#define FREYA_JIT_DEFER_CAPTURE_COUNT_OFFSET 68
#define FREYA_JIT_DEFER_CAPTURES_OFFSET 72

typedef struct {
    int32_t candidate;
    uint32_t captures;
    uint32_t base;
    uint32_t end_offset;
    uint32_t aux;
    uint32_t nested;
    uint32_t miss_offset;
    const FreyaIrStructDecl *borrow_decl;
} FreyaJitInlineSite;

/* Borrowed dynamic self heap fields (proof in inline.c): a
   field whose declared kind is a string or an array-like
   heap object is snapshot-retained into an inline local
   right after the self slot on entry and released in
   reverse field order on exit, exactly the retain and
   release pair the retained concrete copy and its
   writeback performed, so a replaced heap field keeps its
   old value alive until the exit and its finalizer,
   collector buffering, and pool disposal land where the
   shared path lands them. The snapshot slots sit between
   self and the shifted callee locals, so an error unwind
   releases them after the callee locals and before the
   caller locals, the position the self copy release held.
   At most this many heap fields borrow; a structure with
   more keeps the retained copy. The bound matches the
   callee locals and captures bounds in inline.c: the
   snapshot slots extend the inline area by at most that
   many 32-byte slots, and each field costs one snapshot
   retain on entry and one release on exit in generated
   code, the same per-field pair the retained copy paid
   with a field array allocation and its release on
   top. */
#define FREYA_JIT_BORROW_MAX_HEAP_FIELDS 16

static inline int freya_jit_borrow_heap_kind(FreyaTypeKind kind) {
    return kind == FREYA_TYPE_STRING ||
           (freya_value_is_array_like(kind) &&
            kind != FREYA_TYPE_CELL &&
            kind != FREYA_TYPE_REFERENCE);
}

static inline size_t freya_jit_borrow_snapshot_count(
    const FreyaIrStructDecl *decl) {
    size_t count = 0;
    size_t i;
    if (decl == NULL) {
        return 0;
    }
    for (i = 0; i < decl->fields.count; i++) {
        const FreyaIrStructField *field =
            (const FreyaIrStructField *)freya_vec_get(
                &decl->fields, i);
        if (field != NULL && field->type != NULL &&
            freya_jit_borrow_heap_kind(field->type->kind)) {
            count++;
        }
    }
    return count;
}

typedef struct {
    FreyaChunk chunk;
    FreyaCompiledFunction function;
    uint32_t *error_function;
    uint32_t *error_offset;
    uint8_t *inline_check;
    int32_t *depths;
    size_t *entry_map;
    /* Per transformed constant index, the original constant in
       the caller or callee chunk. General emission bakes the
       constant address into native code, and the transformed
       constants array is freed after compilation, so the baked
       address must name the program-owned original. NULL for
       the scalar form, which bakes scalar bits instead. */
    const FreyaValue **constant_ptrs;
    /* Per transformed offset, the guarded closure splice site
       starting there, if any. General form only; NULL for the
       scalar form, which never splices a closure call. */
    FreyaJitInlineSite *sites;
    size_t max_stack;
} FreyaJitInlined;

int freya_jit_inline_small_callees(const FreyaCompiledProgram *program,
                                   size_t function_index,
                                   size_t caller_max_stack,
                                   FreyaJitInlined *out);
/* General-path form: caller_depths is the proven operand depth
   at every caller bytecode offset. */
int freya_jit_inline_general_callees(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths,
    FreyaJitInlined *out);
/* Guarded candidates per call site: up to eight distinct
   fillings splice behind chained guards, ordered by how
   many filling sites in the program name each one, with
   filling program order breaking ties, so the most
   frequent fillings take the first guards and, past
   eight distinct fillings, the guards themselves. A
   filling past the eight named guard-misses every guard
   into the shared helper. The total
   spliced-byte budget per caller bounds the code growth
   the extra bodies can cause, so naming eight candidates
   never grows a caller past the bound four already had,
   and the transform shares that budget fairly among the
   guarded sites of one caller (see inline.c), so one
   wide chain cannot starve a later site. */
#define FREYA_JIT_INLINE_MAX_CANDIDATES 8

/* Closure and trait method candidate provenance
   (provenance.c): per caller bytecode offset, up to
   FREYA_JIT_INLINE_MAX_CANDIDATES distinct candidate
   closure callees at a CALL_VALUE, candidate callbacks
   at a Maybe or Result map or and_then core method, and
   trait methods at a CALL_DYNAMIC, most frequent filling
   first, or -1 where no candidate is named. The run-time
   guards at each
   splice site are the authority; a candidate only has
   to be right often enough to name a hot callee.
   Returns 0 and NULL arrays when no candidate array is
   available. */
typedef struct {
    int32_t *closure[FREYA_JIT_INLINE_MAX_CANDIDATES];
    int32_t *dynamic[FREYA_JIT_INLINE_MAX_CANDIDATES];
} FreyaJitCandidates;

int freya_jit_closure_candidates(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t caller_max_stack, const int32_t *caller_depths,
    FreyaJitCandidates *candidates_out);
void freya_jit_candidates_free(FreyaJitCandidates *candidates);
void freya_jit_inlined_free(FreyaJitInlined *inlined);

int freya_jit_scalar_signature(const FreyaCompiledFunction *function);
/* Operand kind inference for the scalar builtins: proves, by
   dataflow over locals and the operand stack, the kind of the
   first operand at every reachable CALL_BUILTIN in a scalar
   chunk, and that every reachable builtin is one the scalar
   path emits (print, assert, abs, min, max, sqrt, floor,
   ceil) over operands of the proven kind. kinds_out, when
   non-NULL, receives that kind per bytecode offset (integer
   at offsets that are not a reachable builtin, which emission
   still emits but execution cannot reach). inline_check is
   the inlining transform's flagged-call map, or NULL for an
   ordinary chunk: a flagged call has no stack effect, because
   its arguments stay for the splice stores. Returns 0 when a
   builtin or operand kind is not proven, and the function
   then compiles on the general path instead. */
int freya_jit_scalar_builtin_shape(uint8_t builtin, uint8_t argc);
int freya_jit_scalar_builtin_kinds(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *function,
    const uint8_t *inline_check, size_t max_stack,
    uint8_t *kinds_out);

/* General-path slot kind inference: a dataflow over the local
   slots and the operand stack of a general chunk (inlined
   callees included) proving the exact FreyaTypeKind a slot
   holds at every reachable instruction, or
   an unproven marker where no single kind is proven: a
   capture, a cell or reference pointee, a generic or dynamic
   value, a join of two kinds, and every result whose kind the
   producing opcode does not state. depths is the proven
   operand depth per offset from eligibility (negative where
   unreachable); inlined is the inlining transform result, or
   NULL for an ordinary chunk. Returns a malloc'd state table
   of chunk->count rows of max_locals + max_stack kind bytes
   (locals first, then operand slots), or NULL when no proof
   is available and emission must keep every runtime check.
   The caller frees the table. A proven kind never names a
   cell, reference, or dynamic value at the use sites: those
   keep the shared classification and helper paths. */
#define FREYA_JIT_KIND_UNKNOWN 0xff
uint8_t *freya_jit_general_kind_states(
    const FreyaCompiledProgram *program,
    const FreyaCompiledFunction *function,
    const FreyaJitInlined *inlined, const int32_t *depths,
    size_t max_stack);
static inline uint8_t freya_jit_slot_kind(const uint8_t *states,
                                          size_t width,
                                          size_t offset,
                                          size_t slot) {
    return states != NULL ? states[offset * width + slot]
                          : (uint8_t)FREYA_JIT_KIND_UNKNOWN;
}
static inline int freya_jit_kind_is_proven(uint8_t kind) {
    return (kind <= FREYA_TYPE_PTR ||
            kind == FREYA_TYPE_CALLBACK) &&
           kind != FREYA_TYPE_CELL &&
           kind != FREYA_TYPE_REFERENCE &&
           kind != FREYA_TYPE_DYNAMIC;
}
uint16_t freya_jit_read_u16(const FreyaChunk *chunk, size_t offset);
int32_t freya_jit_read_i32(const FreyaChunk *chunk, size_t offset);

/* Compiled code object shared by the scalar and general emitters. */
struct FreyaJitCode {
    void *base;
    size_t size;
    FreyaJitKind kind;
    size_t max_stack;
    size_t locals;
    FreyaJitEntry entry;
    FreyaJitGeneralEntry general_entry;
    /* Windows only: the RUNTIME_FUNCTION table registered with
       RtlAddFunctionTable, inside the code mapping after the
       code bytes, or NULL when no table is registered. */
    void *unwind_table;
};

/* Which prologue shape generated code used, so platform.c can
   build exact Windows unwind (.pdata/.xdata) information for it.
   frame_bytes is the stack allocation in the prologue (scalar
   paths and ARM64 general); epilog_offset is the native offset
   of the epilogue's first register restore (ARM64 only). The
   prologue instruction sequences themselves are documented at
   each emitter and mirrored in platform.c. */
typedef enum {
    FREYA_JIT_UNWIND_NONE = 0,
    FREYA_JIT_UNWIND_X64_SCALAR,
    FREYA_JIT_UNWIND_X64_GENERAL,
    FREYA_JIT_UNWIND_ARM64_SCALAR,
    FREYA_JIT_UNWIND_ARM64_GENERAL
} FreyaJitUnwindKind;

typedef struct {
    FreyaJitUnwindKind kind;
    size_t frame_bytes;
    size_t epilog_offset;
} FreyaJitUnwind;

/* Maps an emitted code buffer into W^X executable memory and wraps
   it as a code object, or returns NULL on allocation failure.
   Implemented in platform.c for each operating system. */
FreyaJitCode *freya_jit_code_from_buffer(FreyaEmitBuffer *buffer,
                                         FreyaJitKind kind,
                                         size_t max_stack,
                                         FreyaJitUnwind unwind);
/* Releases the executable mapping; implemented in platform.c. */
void freya_jit_code_release_mapping(FreyaJitCode *code);

#if FREYA_JIT_SUPPORTED
/* General-path emission for the host architecture; the caller
   proved eligibility and operand depths. */
FreyaJitCode *freya_jit_compile_general(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const int32_t *depths,
    const FreyaJitInlined *inlined);
#endif
#if FREYA_JIT_ARM64
/* Scalar-path ARM64 emission; the caller proved eligibility.
   osr_depths is NULL for ordinary compilation, otherwise the
   proven operand depth per bytecode offset for the on-stack
   replacement prologue entry (inlining is then disabled). */
FreyaJitCode *freya_jit_compile_scalar_arm64(
    const FreyaCompiledProgram *program, size_t function_index,
    size_t max_stack, const FreyaJitInlined *inlined,
    const int32_t *osr_depths);
#endif

/* Integer/boolean comparison classification shared by every
   emission, and the x86-64 condition codes for it: setcc forms
   materialize the comparison, inverse jcc forms branch when it
   is false. The default arm is GE in both tables. */
static inline int freya_jit_is_integer_compare(FreyaOpcode opcode) {
    return (opcode >= FREYA_OPCODE_EQ_INTEGER &&
            opcode <= FREYA_OPCODE_GE_INTEGER) ||
           opcode == FREYA_OPCODE_EQ_BOOLEAN ||
           opcode == FREYA_OPCODE_NE_BOOLEAN;
}

static inline uint8_t freya_jit_x86_compare_setcc(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_EQ_BOOLEAN: return 0x94; /* sete */
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_NE_BOOLEAN: return 0x95; /* setne */
    case FREYA_OPCODE_LT_INTEGER: return 0x9c;  /* setl */
    case FREYA_OPCODE_LE_INTEGER: return 0x9e;  /* setle */
    case FREYA_OPCODE_GT_INTEGER: return 0x9f;  /* setg */
    default: return 0x9d;                   /* setge */
    }
}

static inline uint8_t
freya_jit_x86_compare_inverse_jcc(FreyaOpcode opcode) {
    switch (opcode) {
    case FREYA_OPCODE_EQ_INTEGER:
    case FREYA_OPCODE_EQ_BOOLEAN: return 0x85; /* jne */
    case FREYA_OPCODE_NE_INTEGER:
    case FREYA_OPCODE_NE_BOOLEAN: return 0x84; /* je */
    case FREYA_OPCODE_LT_INTEGER: return 0x8d;  /* jge */
    case FREYA_OPCODE_LE_INTEGER: return 0x8f;  /* jg */
    case FREYA_OPCODE_GT_INTEGER: return 0x8e;  /* jle */
    default: return 0x8c;                   /* jl, for GE */
    }
}

#endif
