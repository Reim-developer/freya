#ifndef FREYA_VM_INTERNAL_H
#define FREYA_VM_INTERNAL_H

#include "freya/vm.h"

#include "core/checked.h"
#include "freya/support.h"
#include "freya/value.h"

#define FREYA_MAX_CALL_DEPTH 256

/* Live VM frames may exceed the call depth by the cleanup
   frames nested inside it: a synthesized cleanup invocation
   does not count toward the call depth (see
   run_cleanup_closure), so a cleanup running at the depth
   ceiling still occupies a frame, and a cleanup that drops
   a suspended generator or task nests the dropped frame's
   cleanups inside its own. The headroom bounds that nesting
   - and the C stack it recurses on - exactly as the call
   depth bounds ordinary recursion; entering a frame past
   it is the recursion-limit error. */
#define FREYA_MAX_FRAMES (FREYA_MAX_CALL_DEPTH + 32)

/* One deferred cleanup. watermark is the stack index of
   the first local declared after registration in the buffer
   that owns the registering frame segment, or SIZE_MAX when
   no local release is interleaved (the REPL session frame,
   whose locals persist). locals_end bounds that segment:
   the registering function's locals in its frame, or the
   inline locals a spliced body binds into in a general JIT
   frame, whose buffer is the VM stack while it runs and
   whose spliced segments sit past the caller locals.
   operand_base is the stack index below which operand
   temporaries belong to an outer segment; on an error
   unwind the temporaries at or above it release before
   this cleanup runs, and the ones below it release with
   the outer cleanup that owns them, exactly as the VM
   stack order releases them. owner is the VM frame count
   at registration, so an on-stack replacement transfer can
   name the records its own frame registered. At block exit
   the locals in [watermark, locals_end) release in reverse
   order before the closure runs, in local and defer-guard
   destruction order. Suspended generator/async frames store
   the watermark relative to their frame base 0 and rebuild
   the remaining fields on unpack.

   A cleanup the JIT inline transform proved local - its
   synthesized lambda never escapes the record - registers
   with its captures inline in the record instead of in a
   heap closure: cleanup names the function and captures
   holds the owned capture values the closure array would
   have held, in the same order and with the same reference
   counts, and closure stays void. Every consumer that
   cannot bind the captures directly (the VM run, the
   segment run, the frame error unwind, and the suspended
   frame pack) materializes the closure from the record at
   that point, so the packed form and every observable
   order are the closure form's. cleanup is -1 in the
   closure form. Generated code writes this layout
   directly; the offsets are asserted in the JIT helpers. */
typedef struct {
    FreyaValue closure;
    size_t watermark;
    size_t locals_end;
    size_t operand_base;
    size_t owner;
    int32_t cleanup;
    uint32_t capture_count;
    FreyaValue captures[FREYA_DEFER_INLINE_CAPTURES];
} FreyaVmDefer;

typedef struct {
    const FreyaCompiledFunction *function;
    size_t ip;
    size_t base;
    size_t writeback_slot;
    FreyaValue *writeback_value;
} FreyaVmFrame;

/* Async channel waiters for one channel: FIFO queues of owned
   send/recv primitive futures that proved not ready. They wait
   here, not in the run queue, so block_on_task rechecks only the
   head of each direction instead of polling every waiter on
   every turn. The queues live in the VM, never in the shared
   channel state, so no Freya value is touched off its thread;
   cross-thread readiness arrives through the reactor. */
typedef struct {
    void *channel;
    FreyaValue *senders;
    size_t send_head;
    size_t send_count;
    size_t send_capacity;
    FreyaValue *receivers;
    size_t recv_head;
    size_t recv_count;
    size_t recv_capacity;
    /* Channel primitives for this channel currently in the
       run queue, by direction. An eager poll at AWAIT must
       not jump a primitive that was awaited or spawned
       earlier and has not been polled yet, so the scheduler
       counts those instead of scanning the run queue. */
    size_t send_run_queued;
    size_t recv_run_queued;
} FreyaChannelWaiters;

/* The libuv reactor (vm_reactor.c), opaque here so no uv
   type reaches the rest of the VM. */
typedef struct FreyaReactor FreyaReactor;

/* One task group (std::asynchronous TaskGroup): the tasks it
   spawned, retained until the group settles, and its state.
   The Freya value is a class holding the registry index as
   its private handle, so copies alias one group and a spawn
   or join through a copy after the group settled is a
   runtime error naming the state. Groups live in the VM,
   never in shared state: a group cannot cross threads. */
enum {
    FREYA_TASK_GROUP_OPEN = 0,
    FREYA_TASK_GROUP_JOINING = 1,
    FREYA_TASK_GROUP_JOINED = 2,
    FREYA_TASK_GROUP_DETACHED = 3
};
typedef struct {
    FreyaValue *tasks; /* owned task values, spawn order */
    size_t count;
    size_t capacity;
    int state;
    int cancelling; /* join was cancelled: children cancel,
                       the join settles cancelled */
    int join_failed; /* the recorded join outcome */
    char join_error[1024];
} FreyaTaskGroupState;

/* Per-function compiled-code facts, resolved once when the
   function compiles so a hot call reads plain fields instead
   of querying the JIT interface for the kind, entry, locals,
   and operand depth on every entry. kind is FREYA_JIT_NONE
   until compilation succeeds; entry, locals, and capacity
   are set for general code, capacity being the exact frame
   buffer size (locals plus operand depth plus slack). */
typedef struct {
    FreyaJitGeneralEntry entry;
    size_t locals;
    size_t capacity;
    uint8_t kind;
} FreyaVmJitCache;

/* Exact place identity for the sort-comparator guard. A
   place is named three ways, and a mutation route may
   present any of them: the SHARED shell of a shared array,
   the physical slot holding a bare array, and the logical
   path (a root place plus field, index, or payload steps)
   the sort storeback will write through. The spine alone
   never identifies the sorted array: a bare copy reached
   through another field, index, or payload place shares the
   spine under value semantics, and mutating that copy is
   allowed and preserved. A stack slot is named by its
   absolute stack index, never by pointer, because the
   operand stack can move while the comparator runs; a heap
   slot (a cell pointee, a field, an element, a payload) is
   named by its address, which copy-on-write cloning of an
   ancestor can move - the path identity catches that case,
   and the guard refreshes its slot identities when an
   ancestor clone or growth moves them. The step bound is
   the written place path the compiler collects (64 written
   steps plus 16 borrowed alias steps); a route searched
   through a runtime ancestor value has no such bound and
   is heap allocated in vm_core.c. */
#define FREYA_PLACE_MAX_STEPS 80

typedef struct {
    uint8_t kind; /* 0 field/tuple, 1 index, 2 payload,
                     3 map value (route search only) */
    uint16_t field;
    int64_t index;
    FreyaValue key; /* map key, route search only */
} FreyaPlaceStep;

typedef struct {
    uint8_t kind; /* 0 none, 1 heap slot, 2 stack slot */
    FreyaValue *heap;
    size_t stack_index;
} FreyaPlaceId;

typedef struct {
    FreyaPlaceId root;
    FreyaPlaceId slot;
    uint16_t step_count;
    FreyaPlaceStep steps[FREYA_PLACE_MAX_STEPS];
    int has_path;
} FreyaPlacePath;

/* The receiver place operands trailing a comparator sort
   core-method call on a bare field or index place: the root
   local, the path steps, and the local holding each index
   step value, exactly as the storeback path names them. */
typedef struct {
    uint16_t root_slot;
    uint16_t step_count;
    uint8_t kinds[FREYA_PLACE_MAX_STEPS];
    uint16_t fields[FREYA_PLACE_MAX_STEPS];
    uint16_t index_slots[FREYA_PLACE_MAX_STEPS];
} FreyaSortPlaceOperands;

/* One comparator sort in progress, linked on the C stack of
   the sort handler for exactly the synchronous comparator
   calls. A mutation of the array being sorted from inside
   the comparator is a runtime error, never a write the
   sorted spine swap or place writeback silently overwrites.
   place is the exact slot the sorted array lives in (none
   for a temporary receiver, whose sort installs nowhere);
   root plus steps is the logical place path when the
   receiver named one, and ids[depth] is the physical slot
   at each path depth, root first, so an ancestor place
   presented by slot alone still resolves its remaining
   route. mutation_failed marks the sort whose comparator
   attempted the mutation, so that sort installs nothing
   and the array keeps its pre-sort contents; an ordinary
   comparator failure keeps the established
   permutation-of-the-snapshot outcome. */
typedef struct FreyaSortGuard {
    struct FreyaSortGuard *prev;
    FreyaArray *shell; /* SHARED shell, NULL for a bare array */
    FreyaArray *spine; /* bare spine, or the shell backing */
    FreyaPlaceId place;
    FreyaPlaceId root;
    uint16_t step_count;
    FreyaPlaceStep steps[FREYA_PLACE_MAX_STEPS];
    FreyaPlaceId ids[FREYA_PLACE_MAX_STEPS + 1];
    int has_path;
    int mutation_failed;
} FreyaSortGuard;

typedef struct {
    FreyaArena *arena;
    const FreyaCompiledProgram *program;
    FreyaDiagList *diags;
    FILE *out;
    FreyaValue *stack;
    size_t stack_count;
    size_t stack_capacity;
    FreyaVmFrame frames[FREYA_MAX_FRAMES];
    size_t frame_count;
    size_t call_depth;
    FreyaVmOptions options;
    FreyaVmStats *stats;
    size_t *call_counts;
    /* Taken loop back edges per function, for on-stack
       replacement: a running frame tiers up when its function's
       count reaches the JIT threshold. */
    size_t *back_edge_counts;
    FreyaJitCode **jit_codes;
    void **jit_scalar_entries; /* FreyaJitEntry per scalar function */
    uint8_t *jit_state; /* 0 uncompiled, 1 compiled, 2 declined */
    /* Per function: the compiled code may be entered at a loop
       head with a live frame. General code always may (resume
       dispatch); scalar code only when compiled through
       compile_osr, because ordinary scalar compilation may have
       inlined callees and remapped locals and offsets. */
    uint8_t *jit_osr_ready;
    FreyaVmJitCache *jit_cache;
    FreyaJitContext jit_ctx;
    /* Recycled general-path frame buffers (see invoke_general). */
    FreyaValue *jit_frame_pool[8];
    size_t jit_frame_pool_capacity[8];
    size_t jit_frame_pool_count;
    /* Recycled generator-pull scratch: the saved caller
       frames and the defer buffer. A pull takes each buffer
       (leaving the cache empty, so a nested pull allocates
       its own) and returns it on exit when the cache is
       still empty, so a hot pull loop allocates neither. */
    FreyaVmFrame *gen_scratch_frames;
    size_t gen_scratch_frames_capacity;
    FreyaVmDefer *gen_scratch_defers;
    size_t gen_scratch_defers_capacity;
    FreyaValue result;
    int suspended; /* a YIELD stopped the current generator resume */
    FreyaValue yield_value; /* owned, valid while suspended */
    int failed;
    uint64_t rng_state;
    int exited;
    int exit_code;
    /* Debugger line-change tracking: the last event reported. */
    const FreyaCompiledFunction *debug_last_function;
    size_t debug_last_line;
    size_t debug_last_depth;
    /* Session chunk run (freya_vm_run_session_chunk): the sole
       frame's locals are extracted here on return instead of
       being released, so the caller keeps its bindings. */
    /* Sandbox: remaining bytecode instructions (SIZE_MAX when
       unlimited) and the resolved capability mask. */
    size_t budget_remaining;
    unsigned capabilities;
    void **ffi_handles;
    char **ffi_names;
    size_t ffi_count;
    size_t ffi_capacity;
    /* Owned values held in C locals by opcode handlers (popped
       operands). A memory-cap longjmp abandons those locals, so
       handlers register them here and recovery releases them;
       normal handler exit unregisters without releasing. */
    FreyaValue *cap_roots;
    size_t cap_root_count;
    size_t cap_root_capacity;
    /* Async event loop: FIFO of owned Future/Task values ready
       to poll. Spawned tasks and awaited futures enter here;
       block_on_task drives it. */
    FreyaValue *spawned;
    size_t spawned_count;
    size_t spawned_capacity;
    size_t block_on_depth;
    /* Task groups by handle (index plus one; zero is no
       group) and the completion sequence stamped on every
       future that settles, so a group join reports the
       first failure by completion order. */
    FreyaTaskGroupState *task_groups;
    size_t task_group_count;
    size_t task_group_capacity;
    uint64_t future_completion_sequence;
    /* Deferred-cleanup failure captured while cancelling a
       task whose cleanup must propagate (a group sibling, a
       pending owned task at the block_on_task boundary):
       the first cleanup message, or the exit it requested.
       Cleared by the cancelling poll that records it. */
    int cancel_cleanup_failed;
    int cancel_cleanup_exited;
    int cancel_cleanup_exit_code;
    char cancel_cleanup_error[512];
    FreyaValue *run_queue;
    size_t run_queue_count;
    size_t run_queue_capacity;
    size_t run_queue_head;
    /* Recycled poll_frame scratch: the operand-stack buffer a
       resumed frame runs on and the saved-frames copy. A poll
       takes each buffer (leaving NULL) and returns it at the
       end, so a nested block_on_task poll allocates its own and the
       outer poll frees instead of overwriting the cache. */
    FreyaValue *poll_stack;
    size_t poll_stack_capacity;
    FreyaVmFrame *poll_saved_frames;
    size_t poll_saved_frames_capacity;
    FreyaChannelWaiters *channel_waiters;
    size_t channel_waiter_count;
    size_t channel_waiter_capacity;
    /* The libuv reactor for this VM, created lazily at the
       first block_on_task and destroyed at VM finish. NULL until
       then, and again after destroy. */
    FreyaReactor *reactor;
    /* Deferred cleanups (defer/using): owned closure records in
       registration order, run last-registered first at block
       exit, return, break, continue, and on unwind. The async
       poll swaps this stack with the task's saved copy. */
    FreyaVmDefer *defers;
    size_t defer_count;
    size_t defer_capacity;
    /* Finalizers with a sequence at or below this floor
       were queued before the cleanup now running started;
       a nested drain leaves them to the outer drain so
       queue order is sequential, never nested. Zero
       outside a finalizer cleanup. */
    uint64_t finalizer_drain_floor;
    int cap_recovery;
    /* Active comparator sorts, innermost first; entries live
       on the sort handler's C stack. A memory-cap longjmp
       abandons those frames, so recovery clears the head
       before unwinding. */
    FreyaSortGuard *sort_guard;
    int session_frame;
    FreyaValue *session_locals;
    size_t session_local_count;
} FreyaVm;

void *freya_vm_xrealloc(void *ptr, size_t size);
/* Sort-comparator mutation guard (vm_core.c). The block
   predicates only test identity; the caller records the
   error through freya_vm_sort_guard_error at its own span
   and abandons the mutation, so the sorted array keeps its
   pre-sort contents. Every route presents the exact place
   it would write: a core method its receiver writeback
   slot, a store its destination path and slot and the new
   value, a mutating path walk the prefix path it steps
   through, a method return its writeback target. A bare
   copy place sharing the sorted spine presents a different
   path and a different slot and stands; the sorted place,
   an ancestor replacement that would move or replace it,
   and a writeback copy whose sorted place changed block. */
/* Decodes the trailing receiver place operands of a
   comparator sort core-method call at operands_offset in
   chunk into out; returns the operand byte count. */
size_t freya_vm_decode_sort_place(const FreyaChunk *chunk,
                                  size_t operands_offset,
                                  FreyaSortPlaceOperands *out);
FreyaPlaceId freya_vm_place_id(FreyaVm *vm, FreyaValue *slot);
FreyaPlaceId freya_vm_place_root_id(FreyaVm *vm, FreyaValue *slot);
int freya_vm_sort_guard_blocks_array(FreyaVm *vm,
                                     FreyaCoreMethod method,
                                     FreyaValue receiver,
                                     FreyaValue *writeback_slot,
                                     const FreyaValue *args,
                                     size_t argc);
int freya_vm_sort_guard_blocks_collection(FreyaVm *vm,
                                          FreyaCoreMethod method,
                                          FreyaValue receiver,
                                          const FreyaValue *args,
                                          size_t argc);
int freya_vm_sort_guard_blocks_store(FreyaVm *vm,
                                     const FreyaPlacePath *path,
                                     FreyaValue *slot,
                                     FreyaValue new_value, int raw);
int freya_vm_sort_guard_blocks_crossing(
    FreyaVm *vm, const FreyaPlacePath *prefix, FreyaValue *slot,
    int64_t index, int deeper);
void freya_vm_sort_guard_promoted(FreyaVm *vm,
                                  const FreyaPlacePath *path,
                                  FreyaValue *pointee_slot);
void freya_vm_sort_guard_array_cloned(FreyaVm *vm,
                                      const FreyaPlacePath *path,
                                      FreyaValue *slot,
                                      FreyaValue clone);
int freya_vm_sort_guard_blocks_writeback(FreyaVm *vm,
                                         FreyaValue *self_slot,
                                         FreyaValue *target_slot);
void freya_vm_sort_guard_writeback_done(FreyaVm *vm,
                                        FreyaValue *target_slot);
void freya_vm_sort_guard_error(FreyaVm *vm, FreyaSpan span);
/* Collection entry slots for the guard route search:
   interleaved key/value pairs for a map, elements for a
   set, live count in count_out. */
FreyaValue *freya_vm_collection_entries(FreyaValue *collection,
                                        size_t *count_out);
void freya_vm_cap_roots_push(FreyaVm *vm, const FreyaValue *values,
                             size_t count);
void freya_vm_cap_roots_pop(FreyaVm *vm, size_t count);
void freya_vm_cap_roots_clear(FreyaVm *vm, size_t count);
void freya_vm_ensure_stack(FreyaVm *vm, size_t extra);
/* Operand-stack push/pop are inline: they run per bytecode
   instruction. Growth is the slow path in vm.c. */
static inline void freya_vm_push(FreyaVm *vm, FreyaValue value) {
    if (vm->stack_count == vm->stack_capacity) {
        freya_vm_ensure_stack(vm, 1);
    }
    vm->stack[vm->stack_count++] = value;
}
static inline FreyaValue freya_vm_pop(FreyaVm *vm) {
    return vm->stack[--vm->stack_count];
}

/* The writeback slot a mutating method stores its receiver
   back into, through a captured-variable cell or reference,
   or NULL when the call has no writeback. The pointer is
   only valid until the VM stack can move. */
static inline FreyaValue *freya_vm_writeback_slot(
    FreyaVm *vm, FreyaVmFrame *frame, uint16_t writeback) {
    FreyaValue *target;
    if (writeback == 0xFFFFu) {
        return NULL;
    }
    target = &vm->stack[frame->base + writeback];
    while (target->kind == FREYA_TYPE_CELL ||
           target->kind == FREYA_TYPE_REFERENCE) {
        target = &target->array->items[0];
    }
    return target;
}

/* Copy-on-write uniqueness for a mutating array or
   collection receiver: mutating in place is
   indistinguishable from the documented copy-and-writeback
   exactly when no alias can observe it - either the receiver
   temporary is the sole owner (refcount 1), or the only
   other owner is the writeback slot itself holding this
   same object (refcount 2). Any alias, iterator source,
   cell, element, or closure capture adds a reference and
   forces the copy. */
static inline int freya_vm_receiver_unique(FreyaVm *vm,
                                           FreyaVmFrame *frame,
                                           uint16_t writeback,
                                           FreyaValue receiver) {
    FreyaValue *slot;
    if (receiver.array->refcount == 1) {
        return 1;
    }
    if (receiver.array->refcount != 2) {
        return 0;
    }
    slot = freya_vm_writeback_slot(vm, frame, writeback);
    return slot != NULL && slot->kind == receiver.kind &&
           slot->array == receiver.array;
}

/* Hand integer formatting for the scalar display paths (print,
   interpolation, map-key diagnostics): snprintf pays format-string
   parsing and locale machinery per number, which dominated the
   interpolation profile. Decimal only, exactly the %lld/%llu
   output, no locale grouping. The digit count comes from
   thresholds so a caller sizing one fused buffer never divides
   twice; writing fills the counted field backwards two digits at
   a time. Buffers hold 21 bytes (20 digits, sign, or NUL). */
static inline size_t freya_vm_u64_digits(uint64_t value) {
    if (value < 10u) return 1;
    if (value < 100u) return 2;
    if (value < 1000u) return 3;
    if (value < 10000u) return 4;
    if (value < 100000u) return 5;
    if (value < 1000000u) return 6;
    if (value < 10000000u) return 7;
    if (value < 100000000u) return 8;
    if (value < 1000000000u) return 9;
    if (value < 10000000000ull) return 10;
    if (value < 100000000000ull) return 11;
    if (value < 1000000000000ull) return 12;
    if (value < 10000000000000ull) return 13;
    if (value < 100000000000000ull) return 14;
    if (value < 1000000000000000ull) return 15;
    if (value < 10000000000000000ull) return 16;
    if (value < 100000000000000000ull) return 17;
    if (value < 1000000000000000000ull) return 18;
    if (value < 10000000000000000000ull) return 19;
    return 20;
}

/* Writes exactly digits decimal digits at out, no terminator.
   digits is freya_vm_u64_digits(value). */
static inline void freya_vm_write_u64(char *out, size_t digits,
                                      uint64_t value) {
    static const char pairs[] =
        "00010203040506070809"
        "10111213141516171819"
        "20212223242526272829"
        "30313233343536373839"
        "40414243444546474849"
        "50515253545556575859"
        "60616263646566676869"
        "70717273747576777879"
        "80818283848586878889"
        "90919293949596979899";
    size_t at = digits;
    while (value >= 100u) {
        unsigned pair = (unsigned)(value % 100u);
        value /= 100u;
        at -= 2;
        out[at] = pairs[pair * 2];
        out[at + 1] = pairs[pair * 2 + 1];
    }
    if (value >= 10u) {
        out[0] = pairs[value * 2];
        out[1] = pairs[value * 2 + 1];
    } else {
        out[0] = (char)('0' + value);
    }
}

/* Formats value at out and NUL-terminates; returns the length
   without the terminator. out holds at least 21 bytes. */
static inline size_t freya_vm_format_u64(char *out, uint64_t value) {
    size_t digits = freya_vm_u64_digits(value);
    freya_vm_write_u64(out, digits, value);
    out[digits] = '\0';
    return digits;
}

static inline size_t freya_vm_format_i64(char *out, int64_t value) {
    /* Magnitude without negating INT64_MIN. */
    uint64_t magnitude = value < 0
                             ? (uint64_t)(-(value + 1)) + 1u
                             : (uint64_t)value;
    size_t digits = freya_vm_u64_digits(magnitude);
    size_t at = 0;
    if (value < 0) {
        out[at++] = '-';
    }
    freya_vm_write_u64(out + at, digits, magnitude);
    out[at + digits] = '\0';
    return at + digits;
}

void freya_vm_runtime_error(FreyaVm *vm, FreyaSpan span,
                            FreyaDiagCode code, const char *message);
/* freya_vm_runtime_error with an explicit caret label and
   help line, for sites where the code table's defaults
   describe a different failure (expect on None is not an
   assertion, a missing map key is not an index bound).
   Either may be NULL for the catalog default. */
void freya_vm_runtime_error_ex(FreyaVm *vm, FreyaSpan span,
                               FreyaDiagCode code,
                               const char *label, const char *help,
                               const char *message);
uint16_t freya_vm_read_u16(const FreyaChunk *chunk, size_t *ip);
int freya_vm_string_compare(const FreyaValue *left, const FreyaValue *right);
/* Bounded substring search over byte strings that may contain
   NUL bytes, so strstr does not apply. An empty needle matches at
   from, clamped to the haystack length. */
int freya_vm_find_substring(const char *haystack,
                            size_t haystack_length,
                            const char *needle, size_t needle_length,
                            size_t from, size_t *at_out);
int freya_vm_scalar_equal(const FreyaValue *left, const FreyaValue *right);
/* Glob matching for fs::glob over UTF-8 text: "*" matches
   any run of characters, "?" exactly one. Bitset NFA
   simulation, O(text * pattern / 64), no backtracking. */
int freya_vm_glob_match(const char *pattern, size_t pattern_length,
                        const char *text, size_t text_length);
void freya_vm_execute(FreyaVm *vm, size_t stop_frame_count);
/* Runs the top count deferred cleanups, preserving the stack
   top. A cleanup failure with no earlier failure propagates;
   during unwind the original failure wins. */
void freya_vm_defer_run(FreyaVm *vm, size_t count, FreyaSpan span);
void freya_vm_defer_run_all(FreyaVm *vm);
/* Registers a cleanup for a general JIT frame segment: the
   closure is owned, watermark and locals_end name the
   segment locals in the JIT frame buffer, and operand_base
   is the stack index the operand temporaries of the segment
   start at. */
void freya_vm_defer_push_segment(FreyaVm *vm, FreyaValue closure,
                                 size_t watermark,
                                 size_t locals_end,
                                 size_t operand_base);
/* Registers a proven-local cleanup with its captures inline
   in the record: the capture values stand on top of the VM
   stack in capture order and move into the record, so no
   closure allocates. The shared registration helper takes
   this path when generated code cannot write the record
   itself (a queued finalizer to drain, a full record
   array to grow). */
void freya_vm_defer_push_inline(FreyaVm *vm, int32_t cleanup,
                                uint32_t capture_count,
                                size_t watermark,
                                size_t locals_end,
                                size_t operand_base);
/* Runs the top count cleanups of a general JIT frame
   segment at a normal block exit: each segment's locals at
   or above its watermark release before its closure, and
   the operand stack below and above them (a return value
   and the operands of the expression the spliced body sits
   in) stays exactly where native code left it. */
void freya_vm_defer_run_segment(FreyaVm *vm, size_t count,
                                FreyaSpan span);
/* Error unwind of one general JIT frame: runs the records
   above floor last-registered first against the frame
   buffer, releasing each segment's operand temporaries and
   watermark locals before its closure, then releases every
   remaining owned slot below owned_top in reverse order.
   The caller has recorded the failure (or exit) the
   cleanups run suppressed under. */
void freya_vm_defer_unwind_frame(FreyaVm *vm, size_t floor,
                                 size_t owned_top,
                                 FreyaSpan span);
/* Packs the active defer records into a heap array of
   closure/watermark pairs for a suspended generator/async
   frame and clears the active stack; unpack installs such an
   array as the active stack and releases its shell. */
FreyaValue *freya_vm_frame_buffer_acquire(FreyaVm *vm,
                                          size_t capacity,
                                          size_t *capacity_out);
void freya_vm_frame_buffer_release(FreyaVm *vm,
                                   FreyaValue *slots,
                                   size_t capacity);
FreyaValue freya_vm_defers_pack(FreyaVm *vm);
void freya_vm_defers_unpack_into(FreyaVm *vm, FreyaValue packed,
                                 FreyaVmDefer *scratch,
                                 size_t scratch_capacity);
/* Runs queued generator-drop finalizers for this VM's program
   at a safe point. Cleanup failure/exit propagates when the VM
   is not already failing/exiting; during unwind it is
   suppressed and the original outcome wins. */
void freya_vm_drain_finalizers(FreyaVm *vm);
/* Shutdown: collect cycles and drain finalizers until neither
   produces more, so a cycle cleanup that resurrects garbage is
   reclaimed by the next collection. */
void freya_vm_collect_and_drain(FreyaVm *vm);
/* Runs packed deferred records against a suspended stack;
   used for cancelled tasks. The caller releases the shells. */
void freya_vm_defer_run_saved(FreyaVm *vm, FreyaValue stack,
                              size_t stack_count, FreyaValue packed);
void freya_vm_maybe_compile(FreyaVm *vm, size_t index);
/* Translates a recorded JIT error (overflow, division by zero,
   recursion limit) into a diagnostic exactly once; a no-op for
   FREYA_JIT_OK and for failures the VM already recorded. */
void freya_vm_translate_jit_error(FreyaVm *vm);
int64_t freya_vm_invoke_native(FreyaVm *vm, size_t index,
                               const int64_t *args);

/* Enters a function frame with owned args already on the stack.
   Captures are retained from the closure environment when non-NULL.
   Returns 0 on depth-limit failure. */
int freya_vm_enter_function(FreyaVm *vm, size_t index, size_t argc,
                            FreyaValue *closure_env,
                            size_t writeback_slot,
                            FreyaValue *writeback_value, FreyaSpan span);

/* Synchronous call used by core methods and iterator adapters.
   Takes ownership of args; result is owned. */
FreyaValue freya_vm_call_sync(FreyaVm *vm, size_t index, FreyaValue *args,
                              size_t argc, FreyaValue *closure_env,
                              FreyaValue *writeback_value, FreyaSpan span);
FreyaValue freya_vm_call_closure_sync(FreyaVm *vm, FreyaValue closure,
                                      FreyaValue *args, size_t argc,
                                      FreyaSpan span);

void freya_vm_call_builtin(FreyaVm *vm, FreyaBuiltin builtin, size_t argc,
                           FreyaSpan span);
void freya_vm_to_string(FreyaVm *vm, FreyaOpcode opcode);
void freya_vm_format_value(FreyaVm *vm, unsigned width,
                           unsigned precision_plus_one);
/* Fused interpolation: count values on the stack, count + 1
   literal constants and count width/precision pairs in the
   operands at operands_offset (the count itself first). One
   allocation holds the whole result; integers format straight
   into it. */
void freya_vm_build_string(FreyaVm *vm, const FreyaChunk *chunk,
                           size_t operands_offset, FreyaSpan span);
void freya_vm_build_collection(FreyaVm *vm, uint8_t is_map,
                               uint16_t count);
int freya_vm_collection_equal(const FreyaValue *left,
                              const FreyaValue *right);
int freya_vm_collection_contains(const FreyaValue *collection,
                                 const FreyaValue *key);
int freya_vm_collection_method(FreyaVm *vm, FreyaCoreMethod method,
                               FreyaValue receiver, FreyaValue *args,
                               size_t aux, FreyaSpan span, int in_place,
                               FreyaValue *result_out,
                               FreyaValue *updated_out);
/* The collection methods (the hot probe methods and the
   cold keys/values/entries/elements/is_empty/clear)
   dispatched straight off the operand stack: no
   popped-argument copies, no memory-cap root registration,
   no sort-guard chain, and the copy-on-write uniqueness
   proof only for a mutating receiver. Returns 1 with the
   operands consumed and the result pushed, or 0 with the
   operands untouched when a guard needs the generic
   dispatch - a sort comparator is running (its mutation
   guard must judge the call) or a memory-cap recovery jump
   is armed (popped operands must register as cap roots for
   the longjmp unwind). */
int freya_vm_collection_method_operands(FreyaVm *vm,
                                        FreyaVmFrame *frame,
                                        FreyaCoreMethod method,
                                        size_t argc,
                                        uint16_t writeback,
                                        size_t aux);
/* Container form conversion. The argument is borrowed; the
   result is owned. Clone returns the bare shallow clone of
   an array, map, or set in either form; share returns the
   SHARED form, aliasing the argument when it is already
   shared and otherwise wrapping a cloned spine, so the bare
   source and the shared form never observe each other. */
FreyaValue freya_vm_container_clone(const FreyaValue *value);
FreyaValue freya_vm_container_share(const FreyaValue *value);
/* A bare shallow copy of an array in either form into
   a result of length elements, the copied prefix
   retained and void slots past it: the copy-on-write
   push, pop, and sort spine, slabbed with its fused
   tail when the elements are tuples of one length,
   and carrying a fused tail of its own when the
   elements are enumerations. */
FreyaValue freya_vm_array_copy(const FreyaValue *source,
                               size_t length);
/* The copy-on-write insert, remove, and reverse
   spines, on the same terms: insert copies every
   element around a void slot at the index for the
   caller to store the inserted element into, remove
   copies every element but the one at the index, and
   reverse copies every element in reverse order. The
   argument is borrowed and stays alive until the copy
   returns; the result is owned. */
FreyaValue freya_vm_array_insert_copy(
    const FreyaValue *source, size_t at);
FreyaValue freya_vm_array_remove_copy(
    const FreyaValue *source, size_t at);
FreyaValue freya_vm_array_reverse_copy(
    const FreyaValue *source);
/* Contents equality for EQUAL and assert_eq/assert_ne:
   containers compare element by element across the bare and
   SHARED forms on an explicit worklist, and a cycle through
   shared containers compares coinductively instead of
   recursing forever. */
int freya_vm_value_equal(const FreyaValue *left,
                         const FreyaValue *right);
FreyaValue freya_vm_collection_index(FreyaVm *vm, FreyaValue base,
                                     FreyaValue index, FreyaSpan span);
/* The value slot of a map entry, for a place walk stepping
   into the entry: borrowed from the map, which the caller
   keeps alive. A missing key records the same diagnostic
   an index read records and returns NULL. */
FreyaValue *freya_vm_map_value_slot(FreyaVm *vm, FreyaValue *map,
                                    const FreyaValue *key,
                                    FreyaSpan span);
/* Map get_or probe: stored value retained, or void when absent.
   Consumes the map and the key. */
FreyaValue freya_vm_map_get_or_probe(FreyaValue base,
                                     FreyaValue key);
/* Map construction/iteration for JSON objects. Insert takes
   ownership of key and value; a duplicate key keeps its first
   position and takes the last value, as map literals do. Entries
   are borrowed interleaved key/value pairs in insertion order. */
FreyaValue freya_vm_map_new(void);
/* Map presized for expected entries: no rehash or entries
   growth while inserting up to that many distinct keys. */
FreyaValue freya_vm_map_new_sized(size_t expected);
void freya_vm_map_insert_owned(FreyaValue *map, FreyaValue key,
                               FreyaValue value);
/* The map hash of a string key from its raw bytes, and insert
   with that hash precomputed, so JSON conversion hashes each
   object key once for its intern cache and the map together. */
uint64_t freya_vm_map_string_hash(const char *data, size_t length);
void freya_vm_map_insert_owned_hashed(FreyaValue *map, FreyaValue key,
                                      FreyaValue value,
                                      uint64_t hash);
/* The collection hash of a key or element value: deterministic,
   exact across the iterative worklist that computes it, and
   declared here so a regression can pin shallow hash values
   against the recursive definition. */
uint64_t freya_vm_hash_value(const FreyaValue *value);
/* Test/diagnostic counters: string byte hashes actually
   computed (a header cache hit counts nothing) and bucket
   slots examined by find/insert probing on this thread,
   never shown in program output. */
size_t freya_vm_string_key_hashes(void);
size_t freya_vm_collection_probes(void);
FreyaValue freya_vm_set_new(void);
/* Set presized for expected elements, as freya_vm_map_new_sized. */
FreyaValue freya_vm_set_new_sized(size_t expected);
void freya_vm_set_insert_owned(FreyaValue *set, FreyaValue element);
/* Live count and borrowed entries of a map (interleaved
   key/value pairs) or a set (elements), in insertion order.
   The layout behind them is vm_collection.c's contract;
   callers never read the shell slots directly. */
size_t freya_vm_map_count(const FreyaValue *map);
const FreyaValue *freya_vm_map_entries(const FreyaValue *map);
/* json::parse / json::stringify; see vm_json.c. Both take
   ownership of the argument and return an owned result. */
FreyaValue freya_vm_json_parse(FreyaVm *vm, size_t result_enum_index,
                               FreyaValue text);
FreyaValue freya_vm_json_stringify(FreyaVm *vm, FreyaValue value,
                                   FreyaSpan span);
/* Result/Maybe constructors: variant 0 is Success/Some, variant 1
   is Failure/None, matching the builtin enum declarations. One
   definition for every std/core surface; argument order is
   (vm, enum_index, ok_or_some, payload) everywhere. */
static inline FreyaValue freya_vm_result_value(FreyaVm *vm,
                                               size_t enum_index,
                                               int ok,
                                               FreyaValue payload) {
    return freya_value_enum(vm->program->enums[enum_index],
                            ok ? 0 : 1, payload);
}
static inline FreyaValue freya_vm_option_value(FreyaVm *vm,
                                               size_t enum_index,
                                               int some,
                                               FreyaValue payload) {
    return freya_value_enum(vm->program->enums[enum_index],
                            some ? 0 : 1, payload);
}
FreyaValue freya_vm_make_iterator_state(FreyaIteratorKind kind,
                                        size_t slots);
int freya_vm_iter_next_raw(FreyaVm *vm, FreyaValue iterator,
                           FreyaSpan span, FreyaValue *out);
/* JIT tiering and OSR transfer (vm_jit_tier.c). */
void freya_vm_unwind(FreyaVm *vm);
FreyaJitKind freya_vm_jit_code_kind(const FreyaVm *vm,
                                    const FreyaJitCode *code);
void freya_vm_jit_compile_main_eagerly(FreyaVm *vm, size_t index);
FreyaValue freya_vm_invoke_general(FreyaVm *vm, size_t index,
                                   size_t argc,
                                   FreyaValue *closure_env,
                                   size_t writeback_slot,
                                   FreyaValue *writeback_value);
void freya_vm_osr_back_edge(FreyaVm *vm, int32_t jump);
/* Moves a borrowed dynamic self back into its dynamic
   value before a native frame's slots release on an
   error exit; see FREYA_JIT_DYNAMIC_BORROW_TAG. */
void freya_vm_restore_borrowed_dynamic(FreyaValue *slots,
                                       size_t count);
void freya_vm_runtime_error_at(FreyaVm *vm,
                               const FreyaCompiledFunction *function,
                               FreyaSpan span, FreyaDiagCode code,
                               const char *message);
void freya_vm_call_std(FreyaVm *vm, FreyaStdFn id, size_t argc,
                       size_t enum_index, FreyaSpan span);
/* Controlled reflection primitives; see vm_reflect.c. Args are
   owned, result owned. enum_index is the Result enum index, except
   reflect_from_json where it is the descriptor index. */
/* std/process Command dispatch (vm_process.c): consumes args. */
FreyaValue freya_vm_process_call(FreyaVm *vm, FreyaStdFn id,
                                 size_t argc, size_t enum_index,
                                 FreyaValue *args, FreyaSpan span);
/* Shared std/process value conversion (vm_process.c), used
   by the synchronous dispatch and the async primitive
   futures (vm_process_async.c) so both forms build the same
   Result values and error text. string_copy returns NULL on
   an embedded NUL byte; output_value consumes output. */
char *freya_vm_process_string_copy(FreyaValue value);
int freya_vm_process_string_array_copy(FreyaValue value,
                                       char ***out,
                                       size_t *count_out);
void freya_vm_process_string_array_free(char **items,
                                        size_t count);
FreyaValue freya_vm_process_error_value(FreyaVm *vm,
                                        size_t enum_index,
                                        const char *message);
FreyaValue freya_vm_process_output_value(
    FreyaVm *vm, size_t enum_index, FreyaCommandOutput *output);
FreyaValue freya_vm_reflect_call(FreyaVm *vm, FreyaStdFn id,
                                FreyaValue *args, size_t argc,
                                size_t enum_index, FreyaSpan span);
void freya_vm_make_iterator(FreyaVm *vm, uint8_t kind, uint16_t aux);
/* Trait objects. Layout of a dynamic heap value:
     [0] concrete value (owned)
     [1] trait name string
     [2] concrete type name string
     [3..] vtable: function indexes, or for a dynamic Iterator built
           from an iterable value the Maybe<T> enum index
   MAKE_DYNAMIC modes mirror FREYA_DYNAMIC_* in ast.h. Stack in:
   concrete/abstract/iterator: trait name, concrete name, value;
   upcast: trait name, source dynamic. CALL_DYNAMIC stack in: dynamic, args.
   Both consume their operands once and push one result. */
void freya_vm_make_dynamic(FreyaVm *vm, uint8_t mode, const FreyaChunk *chunk,
                       size_t entries_offset, uint16_t count);
void freya_vm_call_dynamic(FreyaVm *vm, uint16_t slot, uint16_t argc,
                       uint8_t mutable_self, FreyaSpan span);
/* Calls a dynamic method by vtable slot on an owned dynamic value with
   owned args; result owned. Used by reflection by-name calls. */
FreyaValue freya_vm_dynamic_call_value(FreyaVm *vm, FreyaValue dynamic,
                                   size_t slot, FreyaValue *args,
                                   size_t argc, int mutable_self,
                                   FreyaSpan span);
void freya_vm_iter_next_op(FreyaVm *vm, uint16_t enum_index,
                           FreyaSpan span);
void freya_vm_call_core_method(FreyaVm *vm, FreyaVmFrame *frame,
                               FreyaCoreMethod method, size_t argc,
                               uint16_t writeback, uint16_t aux,
                               const FreyaSortPlaceOperands *place,
                               FreyaSpan span);
void freya_vm_make_closure(FreyaVm *vm, uint16_t index,
                           uint16_t captures);
void freya_vm_call_value(FreyaVm *vm, uint16_t argc, FreyaSpan span);

/* Shared opcode handlers with decoded operands (vm_ops.c). The VM
   dispatch decodes from bytecode; JIT helpers pass baked operands.
   Each consumes its operands exactly once and pushes its result,
   void on a recorded error. */
void freya_vm_op_integer_arithmetic(FreyaVm *vm, FreyaOpcode opcode,
                                FreyaSpan span);
void freya_vm_op_float_arithmetic(FreyaVm *vm, FreyaOpcode opcode,
                                  FreyaSpan span);
void freya_vm_op_comparison(FreyaVm *vm, FreyaOpcode opcode);
void freya_vm_op_contains(FreyaVm *vm, FreyaOpcode opcode);
void freya_vm_op_repeat_string(FreyaVm *vm, FreyaSpan span);
void freya_vm_op_concat(FreyaVm *vm);
void freya_vm_op_build_array(FreyaVm *vm, uint16_t count);
void freya_vm_op_build_tuple(FreyaVm *vm, uint16_t count);
void freya_vm_op_build_struct(FreyaVm *vm, const FreyaChunk *chunk,
                              size_t fields_offset, uint16_t index,
                              uint16_t count);
void freya_vm_op_build_struct_fused(FreyaVm *vm,
                                    const FreyaChunk *chunk,
                                    size_t fields_offset,
                                    uint16_t index, uint16_t count);
void freya_vm_op_build_enum(FreyaVm *vm, uint16_t index,
                            uint16_t variant);
void freya_vm_op_build_array_fused(FreyaVm *vm,
                                   const FreyaChunk *chunk,
                                   size_t operands_offset,
                                   uint16_t count);
void freya_vm_op_build_tuple_fused(FreyaVm *vm,
                                   const FreyaChunk *chunk,
                                   size_t operands_offset,
                                   uint16_t count);
void freya_vm_op_build_enum_fused(FreyaVm *vm,
                                  const FreyaChunk *chunk,
                                  size_t operands_offset,
                                  uint16_t index,
                                  uint16_t variant);
void freya_vm_op_enum_tag(FreyaVm *vm);
void freya_vm_op_enum_payload(FreyaVm *vm);
void freya_vm_op_index_load(FreyaVm *vm, FreyaSpan span);
void freya_vm_op_map_get_or_probe(FreyaVm *vm);
void freya_vm_op_map_get_or_select(FreyaVm *vm);
void freya_vm_op_field_load(FreyaVm *vm, uint16_t field);
void freya_vm_op_slice(FreyaVm *vm, uint8_t flags, FreyaSpan span,
                       int is_string);
void freya_vm_op_store_local(FreyaVm *vm, size_t base,
                             uint16_t slot, int raw,
                             FreyaSpan span);
void freya_vm_op_store_path(FreyaVm *vm, size_t base,
                            const FreyaChunk *chunk,
                            size_t steps_offset, uint16_t root_slot,
                            uint16_t step_count, FreyaSpan span);
void freya_vm_op_store_path_raw(FreyaVm *vm, size_t base,
                                const FreyaChunk *chunk,
                                size_t steps_offset,
                                uint16_t root_slot,
                                uint16_t step_count,
                                FreyaSpan span);
void freya_vm_op_load_path(FreyaVm *vm, size_t base,
                           const FreyaChunk *chunk,
                           size_t steps_offset, uint16_t root_slot,
                           uint16_t step_count, FreyaSpan span);
void freya_vm_op_take_path(FreyaVm *vm, size_t base,
                           const FreyaChunk *chunk,
                           size_t steps_offset, uint16_t root_slot,
                           uint16_t step_count, FreyaSpan span);
void freya_vm_op_enum_tag_path(FreyaVm *vm, size_t base,
                               const FreyaChunk *chunk,
                               size_t steps_offset,
                               uint16_t root_slot,
                               uint16_t step_count,
                               FreyaSpan span);
void freya_vm_op_load_reference_path(FreyaVm *vm, size_t base,
                                     const FreyaChunk *chunk,
                                     size_t steps_offset,
                                     uint16_t root_slot,
                                     uint16_t step_count,
                                     FreyaSpan span);
void freya_vm_op_make_reference(FreyaVm *vm);
/* Method writeback: move a plain self slot into the target,
   writing through a capture or reference cell there, and
   release the old receiver after the store. A self slot
   holding a cell or reference keeps its pointee for the
   closures or aliases sharing that place, so that case
   retains a copy of the pointee exactly as before. */
void freya_vm_writeback_self(FreyaVm *vm, FreyaValue *self_slot,
                             FreyaValue *target, FreyaSpan span);
void freya_vm_op_deref_reference(FreyaVm *vm);
void freya_vm_op_identity(FreyaVm *vm, FreyaOpcode opcode);
void freya_vm_op_collection_compare(FreyaVm *vm, FreyaOpcode opcode);
int freya_vm_has_capability(FreyaVm *vm, unsigned capability,
                            FreyaSpan span, const char *what);
/* Async runtime (vm_async.c): future creation, the event loop,
   spawn_task/block_on_task, cancellation, and core-method support. */
void freya_vm_make_future(FreyaVm *vm, size_t index, size_t argc,
                          FreyaValue *closure_env);
FreyaValue freya_vm_future_primitive(FreyaVm *vm, int primitive,
                                     FreyaValue aux, size_t enum_index);
FreyaValue freya_vm_block_on(FreyaVm *vm, FreyaValue future,
                             FreyaSpan span);
FreyaValue freya_vm_spawn(FreyaVm *vm, FreyaValue future, FreyaSpan span);
/* Explicit task ownership (vm_async.c): detach_task marks a
   task detached, detach_group detaches every task a group
   spawned, and the group primitives create a group, spawn
   into it, and build its join future. */
void freya_vm_detach_task(FreyaVm *vm, FreyaValue task);
/* Marks a future or task outcome observed by an await or
   block_on_task delivery, so the boundary does not report
   its failure a second time. */
void freya_vm_task_observe(FreyaValue future);
void freya_vm_detach_group(FreyaVm *vm, FreyaValue group,
                           FreyaSpan span);
int64_t freya_vm_task_group_new(FreyaVm *vm);
FreyaValue freya_vm_task_group_spawn(FreyaVm *vm, int64_t handle,
                                     FreyaValue future,
                                     FreyaSpan span);
FreyaValue freya_vm_task_group_join(FreyaVm *vm, int64_t handle,
                                    FreyaSpan span);
void freya_vm_task_groups_clear(FreyaVm *vm);
int freya_vm_future_is_done(FreyaValue future);
/* Completes or fails a primitive future and wakes its
   waiters (vm_async.c). Loop thread only; a libuv callback
   never calls these, it only enqueues the future for the
   scheduler to poll. */
void freya_vm_future_complete(FreyaVm *vm, FreyaValue future,
                              FreyaValue result);
void freya_vm_future_fail(FreyaVm *vm, FreyaValue future,
                          const char *message, int cancelled);
/* Async TCP primitive kinds (vm_tcp_async.c), after the
   frame, timer, yield, channel, file, HTTP, and select
   kinds vm_async.c defines. */
enum {
    FREYA_PRIM_TCP_CONNECT = 9,
    FREYA_PRIM_TCP_READ = 10,
    FREYA_PRIM_TCP_WRITE = 11,
    FREYA_PRIM_TCP_READ_BYTES = 12,
    FREYA_PRIM_TCP_WRITE_BYTES = 13,
    FREYA_PRIM_TCP_ACCEPT = 14,
    /* Async child processes (vm_process_async.c). */
    FREYA_PRIM_PROCESS_COMMAND = 15,
    FREYA_PRIM_PROCESS_SPAWN = 16,
    FREYA_PRIM_PROCESS_SPAWN_PIPED = 17,
    FREYA_PRIM_PROCESS_WAIT = 18,
    FREYA_PRIM_PROCESS_WRITE_STDIN = 19,
    FREYA_PRIM_PROCESS_READ_PIPE = 20
};
/* Polls one async TCP primitive future: 1 when it completed
   (the Result is in the future), 0 when it waits on reactor
   readiness. Cancel fails the future cancelled at once and
   tears the wait down; neither runs inside a libuv
   callback. */
int freya_vm_tcp_async_poll(FreyaVm *vm, FreyaValue future,
                            FreyaSpan span);
void freya_vm_tcp_async_cancel(FreyaVm *vm, FreyaValue future);
/* Test seam for the async TCP deadlines: the regression
   suite drives expiry deterministically, which the 30
   second connect and inactivity budgets cannot. A positive
   value replaces the budget for operations started after
   the call; 0 restores the documented 30 seconds. Not part
   of the public API and never called by production code. */
void freya_vm_tcp_async_set_timeout_for_test(int64_t timeout_ms);
/* Polls one async process primitive future
   (vm_process_async.c): 1 when it completed (the Result is
   in the future), 0 when it waits on the reactor child.
   Cancel fails the future cancelled at once and tears the
   operation down; neither runs inside a libuv callback. */
int freya_vm_process_async_poll(FreyaVm *vm, FreyaValue future,
                                FreyaSpan span);
void freya_vm_process_async_cancel(FreyaVm *vm,
                                   FreyaValue future);
int freya_vm_task_cancel(FreyaVm *vm, FreyaValue task);
void freya_vm_future_enqueue(FreyaVm *vm, FreyaValue future);
/* FFI (vm_ffi.c) and host dispatch: consume argc owned args on
   top of the stack, push one owned result. */
void freya_vm_call_extern(FreyaVm *vm, size_t index, size_t argc,
                          FreyaSpan span);
void freya_vm_call_native(FreyaVm *vm, size_t index, size_t argc,
                        FreyaSpan span);
FreyaValue freya_vm_ffi_primitive(FreyaVm *vm, FreyaStdFn fn,
                                  size_t descriptor_index,
                                  FreyaValue *args, FreyaSpan span);
void freya_vm_ffi_finish(FreyaVm *vm);
FreyaValue freya_vm_callback_method(FreyaVm *vm, int method,
                                    FreyaValue receiver,
                                    FreyaSpan span);
/* Threads and channels (vm_thread.c). */
FreyaValue freya_vm_channel_new(FreyaVm *vm, int64_t capacity,
                                FreyaSpan span);
FreyaValue freya_vm_channel_unbounded(void);
int freya_vm_channel_send(FreyaVm *vm, FreyaValue channel,
                          FreyaValue value, FreyaSpan span);
FreyaValue freya_vm_channel_recv(FreyaVm *vm, FreyaValue channel,
                                 size_t enum_index, int blocking,
                                 FreyaSpan span);
int freya_vm_channel_try_recv_value(FreyaVm *vm, FreyaValue channel,
                                    FreyaValue *out, int *closed);
/* Async/select send as a pending send: begin lands at once
   (1), waits as a pending handle (0), or fails on a closed
   channel (-1). Poll reports taken (1), waiting (0), or
   closed first (-1); cancel unlinks a send that has not
   landed so no receiver sees its value. */
int freya_vm_channel_send_begin(FreyaVm *vm, FreyaValue channel,
                                FreyaValue value, FreyaSpan span,
                                void **pending_out);
int freya_vm_channel_send_poll(void *pending);
int freya_vm_channel_send_cancel(void *pending);
/* Eager forms for a poll at the AWAIT point: the same
   transfer, but only when no earlier waiter could claim
   it. A receive refuses while a blocking, async, or select
   receiver waits; a send refuses to begin while a pending
   send, a blocking sender, or a select sender waits, and
   reports -2 for that refusal so the caller suspends and
   the scheduler begins it in order. The check and the
   transfer share the channel mutex, so a counterpart on
   another thread cannot slip between them. */
int freya_vm_channel_try_recv_eager(FreyaVm *vm,
                                    FreyaValue channel,
                                    FreyaValue *out,
                                    int *closed);
int freya_vm_channel_send_begin_eager(FreyaVm *vm,
                                      FreyaValue channel,
                                      FreyaValue value,
                                      FreyaSpan span,
                                      void **pending_out);
/* Polls a pending channel send/recv primitive at the AWAIT
   point, completing it without suspending the awaiting
   frame when the transfer can proceed in FIFO order.
   Returns 1 when the future completed, 0 when the caller
   must suspend as before. Only channel primitives are
   eligible, and only when neither queued nor cancelled:
   creating a future never starts the transfer. */
int freya_vm_future_eager_channel_poll(FreyaVm *vm,
                                       FreyaValue future,
                                       FreyaSpan span);
/* Blocking-select signaling: a select outside block_on_task has
   no loop to park on, so it parks on this process-wide
   condition and channel state changes broadcast here. Async
   loops are not woken this way: they register per-channel
   interest and wake through their own reactor (below), so
   a channel signal wakes only the VMs waiting on it. */
void freya_vm_reactor_signal(void);
uint64_t freya_vm_reactor_generation(void);
/* Parks until the reactor generation moves or wait_ms passes
   (negative waits without a deadline). */
void freya_vm_reactor_wait(uint64_t generation, int64_t wait_ms);
/* The libuv reactor (vm_reactor.c): one loop per VM, created
   lazily, never the default loop. block_on_task drives it with
   UV_RUN_NOWAIT while work is runnable and UV_RUN_ONCE to
   park, never UV_RUN_DEFAULT. Callbacks only enqueue
   futures; they never run Freya code. */
FreyaReactor *freya_vm_reactor_ensure(FreyaVm *vm);
void freya_vm_reactor_retain(FreyaReactor *reactor);
void freya_vm_reactor_release(FreyaReactor *reactor);
/* Thread-safe wakeup through uv_async; a no-op once the
   reactor is closing. The caller holds a reactor reference
   (channel interest) across the call. */
void freya_vm_reactor_wake(FreyaReactor *reactor);
void freya_vm_reactor_run_nowait(FreyaVm *vm);
/* Whether a non-blocking loop run could deliver a callback:
   pending io, or a finished timer awaiting its close
   callback. With neither, the only pending handle is the
   async wake, whose callback is a no-op, and the scheduler
   skips the run. */
int freya_vm_reactor_needs_nowait(FreyaVm *vm);
void freya_vm_reactor_run_once(FreyaVm *vm);
/* Pending-io count for deadlock detection: armed timers,
   queued file/DNS work, armed tcp waits, and in-flight
   https transfers whose completion nobody has observed. */
size_t freya_vm_reactor_pending_io(FreyaVm *vm);
void freya_vm_reactor_pending_io_add(FreyaVm *vm, int delta);
/* Queued blocking work on the libuv threadpool: file and
   DNS operations run through uv_queue_work, never a thread
   per operation. The pool is process-global and shared by
   every VM loop; its size is libuv's UV_THREADPOOL_SIZE
   environment variable, default 4, read once when the pool
   first initializes. Freya validates the variable before
   that first queue (see freya_vm_threadpool_size_valid) so
   an invalid value fails the operation explicitly instead
   of reaching libuv's atoi parsing, where 0 and
   non-numeric text silently become 1 and a negative value
   wraps to the 1024 maximum. The work callback runs on a
   pool thread and touches only its argument, never Freya
   values; the after callback runs on the loop thread,
   enqueues the future for the scheduler, releases the
   glue's owned future reference exactly once, and calls
   release_arg exactly once, including when queued work is
   cancelled before it starts. Neither callback runs Freya
   code. The returned handle carries the caller's slot
   reference; release it once the result is observed or the
   wait is cancelled. */
typedef struct FreyaWork FreyaWork;
typedef void (*FreyaWorkFn)(void *argument);
int freya_vm_reactor_queue_work(FreyaVm *vm, FreyaValue future,
                                FreyaWorkFn work,
                                FreyaWorkFn release_arg,
                                void *argument,
                                FreyaWork **work_out,
                                const char **error_out);
void *freya_vm_reactor_work_argument(FreyaWork *work);
/* Requests cancellation of queued work: work that has not
   started never runs, work already running finishes and
   its result is discarded by the caller. Also settles the
   pending-io accounting at once, so a cancelled wait does
   not mask deadlock detection while running work drains.
   Loop thread only. */
void freya_vm_reactor_work_cancel(FreyaWork *work);
void freya_vm_reactor_work_release(FreyaWork *work);
/* UV_THREADPOOL_SIZE validation: NULL (unset, libuv default
   4) is valid; a set value is valid only as decimal digits
   forming 1 to 1024, libuv's documented maximum. Empty,
   signed, spaced, trailing-junk, zero, and over-maximum
   values are invalid. Pure; exposed for the regression
   suite because the pool initializes once per process. */
int freya_vm_threadpool_size_valid(const char *value);
/* Arms a one-shot uv_timer that enqueues future at the
   deadline. Idempotent per future; the glue retains the
   future and releases it exactly once in the close
   callback. Returns 0 when the timer could not start. */
int freya_vm_reactor_timer_start(FreyaVm *vm, FreyaValue future,
                                 int64_t deadline_ms);
/* Cancels the timer armed for future, if any. Idempotent. */
void freya_vm_reactor_timer_cancel(FreyaVm *vm, FreyaValue future);
/* Tracks an async select so VM destroy can destroy it
   (removing its channel interest) even when its future was
   abandoned pending. */
/* Async TCP readiness (vm_reactor_tcp.c): one uv_poll
   handle per socket per reactor, multiplexing every wait
   on that socket, because libuv forbids multiple active
   poll handles for one socket and a stream read and write
   wait at once in the full-duplex shape. A wait retains
   its future (a GC root) and counts as pending io until it
   finishes, is cancelled, or is detached at VM destroy,
   releasing the future exactly once on the loop thread.
   The poll callback only marks waits ready and enqueues
   their futures; it never runs Freya code and never
   completes an operation, so cancellation racing readiness
   is resolved by scheduler poll order on one thread.
   Events are 1 readable, 2 writable. socket_value is the
   platform socket as an integer; handle_key is the std/tcp
   handle for close notification, or 0 for a connect socket
   not yet in the table. argument and detach belong to the
   operation state: detach runs at VM destroy while the
   heap is whole. Returns NULL with a static message in
   *error_out when the poll handle cannot start. */
typedef struct FreyaTcpWait FreyaTcpWait;
typedef void (*FreyaTcpDetachFn)(void *argument);
FreyaTcpWait *freya_vm_reactor_tcp_wait_start(
    FreyaVm *vm, FreyaValue future, uint64_t socket_value,
    int64_t handle_key, int events, void *argument,
    FreyaTcpDetachFn detach, const char **error_out);
/* Finishes a wait on the loop thread: unlinks it, settles
   pending io, releases its future reference, and frees it.
   The caller then releases its socket borrow, so the poll
   handle is stopped before the descriptor can close. */
void freya_vm_reactor_tcp_wait_finish(FreyaTcpWait *wait);
/* Whether the poll callback fired since the last take, for
   operations whose attempt is not self-distinguishing: a
   connect in progress and a connect that landed both report
   no socket error, so only readiness settles it. Taking
   clears the flag; level-triggered readiness fires again
   while the socket stays ready. */
int freya_vm_reactor_tcp_wait_take_ready(FreyaTcpWait *wait);
/* Wakes every reactor waiting on handle, from any thread:
   closing a stream or listener fails its pending async
   operations promptly instead of leaving them to their
   deadline. A no-op when nothing waits on the handle. */
void freya_vm_reactor_tcp_close_notify(int64_t handle);
/* Tracks one live async TCP operation state so VM destroy
   detaches it even before any wait is armed (a connect
   still resolving its hostname on the threadpool has no
   socket to poll yet). Untrack on completion or
   cancellation; detach at destroy untracks itself. */
void freya_vm_reactor_tcp_track(FreyaVm *vm, void *argument,
                                FreyaTcpDetachFn detach);
void freya_vm_reactor_tcp_untrack(FreyaVm *vm, void *argument);
/* Async HTTPS on the libcurl multi handle
   (vm_reactor_curl.c): one multi handle per reactor,
   socket interest mapped to uv_poll, libcurl's timeout
   and the Freya policy deadlines mapped to one uv_timer.
   Async HTTPS never queues on the threadpool. A wait
   retains its future (a GC root) and counts as pending
   io until it finishes, is cancelled, or is detached at
   VM destroy, releasing the future exactly once on the
   loop thread. Cancellation removes the easy handle from
   the multi handle for real. The request is borrowed by
   the transfer until the result is taken or the wait is
   cancelled; detach at destroy runs after the transfer
   is freed, while the heap is whole. Start returns 1
   started, 0 with early_result holding the final
   validation or setup Failure, or -1 with a static
   message in *error_out. */
typedef struct FreyaHttpsWait FreyaHttpsWait;
typedef void (*FreyaHttpsDetachFn)(void *argument);
int freya_vm_reactor_https_start(FreyaVm *vm, FreyaValue future,
                                 const FreyaHttpRequest *request,
                                 void *argument,
                                 FreyaHttpsDetachFn detach,
                                 FreyaHttpsWait **wait_out,
                                 FreyaHttpResult *early_result,
                                 const char **error_out);
int freya_vm_reactor_https_is_done(FreyaHttpsWait *wait);
/* Takes the finished result and frees the wait. */
void freya_vm_reactor_https_take_result(
    FreyaHttpsWait *wait, FreyaHttpResult *result);
/* Cancels the transfer for real and frees the wait. */
void freya_vm_reactor_https_cancel(FreyaHttpsWait *wait);
/* Polls one async HTTPS primitive future
   (vm_https_async.c): 1 when it completed, 0 when it
   waits on the multi handle. Cancel fails the future
   cancelled at once and removes the transfer; neither
   runs inside a libuv or libcurl callback. */
int freya_vm_https_async_poll(FreyaVm *vm, FreyaValue future);
void freya_vm_https_async_cancel(FreyaVm *vm, FreyaValue future);
/* Async child processes on the reactor
   (vm_reactor_process.c): uv_spawn and uv_pipe own spawn,
   pipe, and exit semantics; this boundary is the thin
   explicit wrapper. An async child is a negative integer
   handle, distinct from the synchronous child table, and
   is bound to the reactor that spawned it: operations from
   another VM fail instead of touching its handles off the
   loop thread. Spawn borrows spec for the call and reports
   failure with a malloc'd message, exactly as the
   synchronous spawn does. */
typedef struct FreyaProcOp FreyaProcOp;
typedef void (*FreyaProcDetachFn)(void *argument);
int freya_vm_reactor_process_spawn(FreyaVm *vm,
                                   const FreyaCommandSpec *spec,
                                   int64_t *handle_out,
                                   char **error_out);
int freya_vm_reactor_process_is_async_handle(int64_t handle);
int64_t freya_vm_reactor_process_id(int64_t handle);
int freya_vm_reactor_process_kill(FreyaVm *vm, int64_t handle,
                                  char **error_out);
int freya_vm_reactor_process_close_stdin(FreyaVm *vm,
                                         int64_t handle,
                                         char **error_out);
/* Synchronous wait on an async child: pumps this VM's loop
   (never the scheduler) until the child is collected, with
   the synchronous wait contract and output ownership. */
int freya_vm_reactor_process_wait_sync(
    FreyaVm *vm, int64_t handle, int64_t timeout_ms,
    FreyaCommandOutput *output);
/* One pending async operation on a child: wait (with the
   output deadline in timeout_ms, 0 for none), one pipe
   read, or one stdin write. The operation retains its
   future (a GC root) and counts as pending io until it is
   finished, cancelled, or detached at VM destroy,
   releasing the future exactly once on the loop thread.
   Callbacks only record state and enqueue the future; the
   scheduler poll that follows takes the outcome through
   op_poll and then finishes the operation. Start returns
   the operation, or NULL with a malloc'd failure message.
   argument and detach belong to the operation state:
   detach runs at VM destroy while the heap is whole. */
FreyaProcOp *freya_vm_reactor_process_wait_start(
    FreyaVm *vm, FreyaValue future, int64_t handle,
    int64_t timeout_ms, void *argument,
    FreyaProcDetachFn detach, char **error_out);
FreyaProcOp *freya_vm_reactor_process_read_start(
    FreyaVm *vm, FreyaValue future, int64_t handle, int stream,
    int64_t max_bytes, int64_t timeout_ms, void *argument,
    FreyaProcDetachFn detach, char **error_out);
FreyaProcOp *freya_vm_reactor_process_write_start(
    FreyaVm *vm, FreyaValue future, int64_t handle,
    const char *data, size_t length, int64_t timeout_ms,
    void *argument, FreyaProcDetachFn detach, char **error_out);
/* 1 when the operation outcome is ready: a wait fills
   output (consuming the child on success and on the
   capture-limit failure alike, as the synchronous wait
   does), a read fills pipe_read, a write fills written.
   0 with a malloc'd message in error_out is a Failure
   outcome; -1 means still pending. Exactly one outcome is
   taken, then op_finish releases the operation. */
int freya_vm_reactor_process_op_poll(FreyaProcOp *op,
                                     FreyaCommandOutput *output,
                                     FreyaPipeRead *pipe_read,
                                     int64_t *written_out,
                                     char **error_out);
/* Finishes a taken operation, or cancels a pending one.
   Cancelling a wait, read, or write leaves the child
   running and usable; kill_child is for the output form,
   whose child nobody else can collect, and discards it. */
void freya_vm_reactor_process_op_finish(FreyaProcOp *op);
/* Kills and discards a child nobody can collect (a command
   form whose wait could not start): the handle goes stale
   and the glue frees when the exit callback reaps it. */
void freya_vm_reactor_process_discard(FreyaVm *vm,
                                      int64_t handle);
void freya_vm_reactor_process_op_cancel(FreyaProcOp *op,
                                        int kill_child);
void freya_vm_reactor_select_track(FreyaVm *vm, void *select);
void freya_vm_reactor_select_untrack(FreyaVm *vm, void *select);
/* Closes every handle, runs the closing callbacks, and
   closes the loop; a UV_EBUSY loop close is a glue bug. */
void freya_vm_reactor_destroy(FreyaVm *vm);
/* Per-VM channel interest: a channel state change wakes
   only the reactors registered on that channel. Add and
   remove are paired by the waiter or select that waits;
   the registration holds a reactor reference. */
void freya_vm_channel_interest_add(void *channel,
                                   FreyaReactor *reactor);
void freya_vm_channel_interest_remove(void *channel,
                                      FreyaReactor *reactor);
/* Registers or removes the VM reactor's interest on every
   channel of an async select. Idempotent per direction. */
void freya_vm_select_reactor_interest(FreyaVm *vm, void *select,
                                      int delta);
/* Releases leftover channel waiter futures at VM finish,
   removing their channel interest first. */
void freya_vm_channel_waiters_clear(FreyaVm *vm);
/* Select statement runtime (vm_thread.c). Create takes
   ownership of the descriptor argument values. */
void *freya_vm_select_create(FreyaVm *vm, FreyaValue *args,
                             size_t argc, FreyaSpan span);
int freya_vm_select_try(FreyaVm *vm, void *select,
                        FreyaValue *result_out,
                        const char **error_out);
int64_t freya_vm_select_deadline(void *select);
void freya_vm_select_destroy(void *select);
FreyaValue freya_vm_select_blocking(FreyaVm *vm, FreyaValue *args,
                                    size_t argc, FreyaSpan span);
void freya_vm_channel_async_recv_interest(FreyaValue channel,
                                          int delta);
/* Identity of the shared channel state behind a handle, for
   scheduler bookkeeping. Handles copied across threads wrap the
   same state, so identity is the state, not the handle array. */
void *freya_vm_channel_identity(FreyaValue channel);
void freya_vm_channel_close(FreyaValue channel);
int freya_vm_channel_is_closed(FreyaValue channel);
FreyaValue freya_vm_thread_spawn(FreyaVm *vm, FreyaValue closure,
                                 FreyaSpan span);
FreyaValue freya_vm_join_handle_join(FreyaVm *vm, FreyaValue handle,
                                     size_t enum_index, FreyaSpan span);
void freya_vm_register_native_finalizers(void);
int freya_vm_call_closure(FreyaArena *arena,
                          const FreyaCompiledProgram *program,
                          FreyaDiagList *diags, FILE *out,
                          FreyaVmOptions options, FreyaValue closure,
                          FreyaValue *result_out);
/* Generator creation/resume; see vm_generator.c for the state layout.
   Make consumes argc owned args on top of the stack (plus retained
   captures from closure_env) and pushes the Iterator value. Next
   returns 1 with an owned element, 0 when exhausted or failed. */
void freya_vm_make_generator(FreyaVm *vm, size_t index, size_t argc,
                             FreyaValue *closure_env);
int freya_vm_generator_next(FreyaVm *vm, FreyaValue iterator,
                            FreyaSpan span, FreyaValue *out);

#endif
