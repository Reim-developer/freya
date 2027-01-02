#include <stdlib.h>
#include <string.h>

#include "jit/internal.h"

/* Small-callee inlining for both JIT paths, done as a bytecode
   transform before either emitter runs, so both architectures
   and both paths share one implementation and one set of rules.

   A call site is inlined when the callee is eligible on the
   caller's path (scalar callees only into scalar callers; a
   scalar or general leaf into a general caller) and is small.
   A general callee that itself calls only direct, method,
   closure, and dynamic callees splices as its own inlining
   transform, so a closure calling a captured closure
   splices into its caller with the inner splice inside it
   instead of paying a native frame for the outer call. A
   call inside the body that the transform could not splice
   - no candidate, too large, past the nesting cap - keeps
   the shared helper, entering at the depth the splice
   counted for its frame. A guarded candidate may repeat
   in the transform chain to the nesting cap, so a wrapper
   closure wrapping a wrapper splices level by level; a
   direct or method cycle never splices, and a transform
   work budget bounds the compile time a branching nest
   can spend. The body chunk is spliced into the caller chunk
   with its locals remapped into an inline area after the
   caller's locals (shared by every site, since a spliced body
   cannot re-enter the same area: nested splices live inside
   the body's own inline area, and a shared-path call inside
   a body would have kept the callee unspliced), its constants
   appended, its jumps relocated, its nested splice marks
   rebased, and each RETURN rewritten as a jump to the splice
   exit, leaving the result on the operand stack exactly where a
   call would. On the general path the exit also releases every
   body local, nested inline area included: the compiler's own
   scope releases already ran, so each is a void-slot check,
   and no owned value can linger in the inline area between
   calls even on a path the compiler left unreleased. The
   result is a separately retained value, so releasing a
   local it aliases cannot free it.

   Three things must not change observably. The recursion depth
   limit: the original CALL instruction stays in the transformed
   chunk flagged in inline_check, and the emitters emit only the
   finalizer drain (general path) and the depth check for it. A
   splice whose body contains a splice of its own also counts
   its frame in the shared depth while the body runs - the
   flagged entry increments it after the guard and depth check,
   the exit decrement restores it, and a guard miss lands past
   the decrement - so a nested guard check and a nested
   guard-miss helper enter at exactly the depth a real frame
   would have.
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
   aliases sharing that place keep reading it. A known small closure call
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

   A mutable-self dynamic splice whose candidate body is a
   narrow leaf borrows the concrete self instead of
   retaining a copy of it: the entry guard proves the
   concrete value is the candidate structure with no sort
   comparator guard active, then moves the concrete value
   out of the dynamic value into the inline self slot, and
   the exit moves it back before releasing the dynamic
   value. The copy the shared path binds and the writeback
   that returns it - a field array allocation, its
   release, and the old concrete release on every call -
   never happen. The proof that makes the move
   unobservable is dynamic_borrow_leaf below: the body
   makes no call, creates no closure, iterator, reference,
   or defer, never rebinds or releases self, and mutates
   self only through field steps the declared field types
   prove stay inside the structure, so nothing inside the
   body can observe the dynamic value while its concrete
   slot is void or reach the self place except through
   the inline slot. Every instruction that can fail runs
   before the first self mutation in execution order (a
   backward jump bars a failing instruction anywhere in a
   mutating body), so an error exit always finds self
   unmutated; the kept dynamic value carries a borrow tag
   naming the self slot, and the frame cleanup moves self
   back before releasing the slots or running any
   deferred cleanup, exactly the state the shared path
   leaves on an error. No ancestor frame in the splice
   chain carries a defer, so no deferred cleanup can run
   while the borrow is active either. A heap field - a
   string or an array-like object, at most
   FREYA_JIT_BORROW_MAX_HEAP_FIELDS of them - is
   snapshot-retained into an inline local right after the
   self slot on entry and released in reverse field order
   at the exit, the retain and release pair the copy and
   its writeback performed: a heap field the body replaces
   keeps its old value alive in the snapshot until the
   exit, so its finalizer, collector buffering, and pool
   disposal land exactly where the shared path lands
   them, and the snapshot slots release on an error
   unwind after the callee locals, where the self copy
   release stood. Every other field is plain: a scalar, a
   range, a pointer, or a structure, tuple, or enumeration
   whose nested fields are plain in turn, with strings
   the only heap leaves, so retaining and releasing the
   copy of a plain field could only adjust string counts
   and pool slot storage, neither of which queues a
   finalizer or buffers a collector root.
   Any candidate outside the proof splices with the
   retained copy and writeback exactly as before, and a
   guard miss - a different concrete type, a fused payload
   tail, an active sort guard - takes the next candidate
   or the shared helper with the operand stack untouched.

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
   frame is separate from the inline area. Core method,
   builtin, and std calls, closure creation, iteration,
   and suspension keep the callee unspliced, exactly as
   the leaf rule did: their operands or suspension state
   name the callee frame itself. */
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
    while (ip < callee->chunk.count) {
        size_t length =
            freya_bytecode_instruction_length(&callee->chunk, ip);
        FreyaOpcode opcode = (FreyaOpcode)callee->chunk.code[ip];
        if (length == 0) {
            return 0;
        }
        if (general ? !general_leaf_opcode(opcode)
                    : opcode == FREYA_OPCODE_CALL || length > 5) {
            leaf = 0;
            if (opcode != FREYA_OPCODE_CALL &&
                opcode != FREYA_OPCODE_CALL_METHOD &&
                opcode != FREYA_OPCODE_CALL_VALUE &&
                opcode != FREYA_OPCODE_CALL_DYNAMIC) {
                spliceable = 0;
            }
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
                opcode == FREYA_OPCODE_CALL_DYNAMIC) {
                guarded_sites_seen++;
            }
        }
        if ((opcode == FREYA_OPCODE_CALL ||
             (opcode == FREYA_OPCODE_CALL_METHOD && general) ||
             (opcode == FREYA_OPCODE_CALL_VALUE && general &&
              candidates.closure[0] != NULL &&
              candidates.closure[0][ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 1)) ||
             (opcode == FREYA_OPCODE_CALL_DYNAMIC && general &&
              candidates.dynamic[0] != NULL &&
              candidates.dynamic[0][ip] >= 0 &&
              depth > freya_jit_read_u16(chunk, ip + 3))) &&
            ip + length < chunk->count &&
            inlined_bytes < FREYA_JIT_INLINE_MAX_TOTAL_BYTES) {
            int is_closure =
                opcode == FREYA_OPCODE_CALL_VALUE;
            int is_dynamic =
                opcode == FREYA_OPCODE_CALL_DYNAMIC;
            int is_guarded = is_closure || is_dynamic;
            int dynamic_mutable =
                is_dynamic && chunk->code[ip + 5] != 0;
            uint16_t argc = freya_jit_read_u16(
                chunk, ip + (is_closure ? 1 : 3));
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
               budget as before. */
            int32_t candidate_list
                [FREYA_JIT_INLINE_MAX_CANDIDATES];
            size_t candidate_count = 0;
            size_t candidate_at;
            size_t emitted = 0;
            size_t site_budget =
                FREYA_JIT_INLINE_MAX_TOTAL_BYTES - inlined_bytes;
            size_t site_used = 0;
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
            }
            size_t previous_flagged = SIZE_MAX;
            size_t skip_jumps[FREYA_JIT_INLINE_MAX_CANDIDATES];
            size_t skip_count = 0;
            if (is_guarded) {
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
            } else {
                candidate_list[candidate_count++] =
                    freya_jit_read_u16(chunk, ip + 1);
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
                   shared helper on a guard miss. */
                flagged_offset = builder.count;
                if (!builder_emit(&builder, chunk->code + ip, length,
                                  (uint32_t)function_index,
                                  (uint32_t)ip, depth)) {
                    free(offset_map);
                    callee_plan_free(&plan);
                    goto fail;
                }
                builder.caller_insn[flagged_offset] = 1;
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
                builder.sites[flagged_offset].nested =
                    plan.has_nested ? 1 : 0;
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
                                    5) {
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
                if (plan.has_nested) {
                    /* Restore the call depth the flagged
                       entry incremented for the nested body.
                       A guard miss lands past this byte, at
                       the end offset recorded below. */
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
                if (plan.locals + snapshot_count +
                        (dynamic_mutable ? 1 : 0) >
                    inline_locals) {
                    inline_locals = plan.locals + snapshot_count +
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
                if (previous_flagged != SIZE_MAX) {
                    builder.sites[previous_flagged].miss_offset =
                        (uint32_t)flagged_offset;
                }
                previous_flagged = flagged_offset;
                if (candidate_at + 1 < candidate_count) {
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
        }
        ip += length;
    }
    freya_jit_candidates_free(&candidates);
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
