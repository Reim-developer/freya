#include "vm/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "core/bytes.h"
#include "core/utf8.h"
#include "freya/gc.h"
#include "freya/value.h"
#include "runtime/gc_internal.h"


/* Stack VM. Operand-stack values and frame locals are owned
   references: loading a local retains, storing transfers, and every
   instruction consumes its operands exactly once. Because owned
   references contribute to reference counts, the cycle collector
   sees VM stack and frame values as external references and never
   collects reachable cycles or mid-expression temporaries.
   Call frames live in a fixed array and locals live on the value
   stack, so recursion is bounded by the frame limit, never by the
   C call stack. */

typedef FreyaVmFrame Frame;
typedef FreyaVm Vm;

/* UBSan's function sanitizer verifies a type hash stored just
   before the callee entry point. Generated JIT code carries no
   such metadata, so the check reads the byte before the code
   mapping and faults. The two functions that call into generated
   code opt out of that one check; every other sanitizer check in
   them stays on. */
#if defined(__clang__)
#define FREYA_CALLS_GENERATED_CODE __attribute__((no_sanitize("function")))
#else
#define FREYA_CALLS_GENERATED_CODE
#endif

/* Kept as the VM-internal name (declared in vm/internal.h);
   the fatal-allocation behavior itself lives in core. */
void *freya_vm_xrealloc(void *ptr, size_t size) {
    return freya_xrealloc(ptr, size);
}

void freya_vm_ensure_stack(FreyaVm *vm, size_t extra) {
    if (vm->stack_count + extra > vm->stack_capacity) {
        size_t capacity = vm->stack_capacity == 0 ? 256 : vm->stack_capacity;
        while (capacity < vm->stack_count + extra) {
            capacity *= 2;
        }
        vm->stack = (FreyaValue *)freya_vm_xrealloc(vm->stack,
                                           capacity * sizeof *vm->stack);
        vm->stack_capacity = capacity;
    }
}

/* A runtime error raised inside a std module (a builtin
   precondition such as crypto::random_bytes(-1), whose span
   is the builtin call inside std/crypto.frey) belongs at
   the user's call site, not at a std-internal path that may
   name a build cache. When the innermost frame is stdlib,
   walk out through the std frames to the first non-std
   caller and re-anchor span and file to its call
   instruction. An error whose whole stack is std (the
   build executor) keeps its own span, and an error in user
   code called back from std keeps the user span it already
   has, because its innermost frame is not stdlib. */
static void runtime_error_anchor(FreyaVm *vm,
                                 const FreyaCompiledFunction *innermost,
                                 FreyaSpan *span,
                                 const char **file) {
    size_t i;
    *file = innermost != NULL ? innermost->file : NULL;
    if (innermost == NULL || !innermost->is_stdlib) {
        return;
    }
    for (i = vm->frame_count; i > 0; i--) {
        const FreyaVmFrame *frame = &vm->frames[i - 1];
        if (!frame->function->is_stdlib) {
            const FreyaChunk *chunk = &frame->function->chunk;
            if (frame->ip > 0 && frame->ip <= chunk->count) {
                *span = chunk->spans[frame->ip - 1];
            }
            *file = frame->function->file;
            return;
        }
    }
}

/* The caller names the runtime diagnostic code; the code
   table supplies the caret label and help line. Nothing here
   guesses a class from the message text. */
void freya_vm_runtime_error_ex(FreyaVm *vm, FreyaSpan span,
                               FreyaDiagCode code,
                               const char *label, const char *help,
                               const char *message) {
    if (!vm->failed) {
        const char *file = NULL;
        runtime_error_anchor(
            vm,
            vm->frame_count > 0
                ? vm->frames[vm->frame_count - 1].function
                : NULL,
            &span, &file);
        vm->diags->current_file = file;
        freya_diag_add_ex(vm->arena, vm->diags, span, code,
                          label, help, "%s", message);
        vm->diags->current_file = NULL;
    }
    vm->failed = 1;
}

void freya_vm_runtime_error(FreyaVm *vm, FreyaSpan span,
                            FreyaDiagCode code, const char *message) {
    freya_vm_runtime_error_ex(vm, span, code, NULL, NULL,
                              message);
}

void freya_vm_runtime_error_at(FreyaVm *vm,
                               const FreyaCompiledFunction *function,
                               FreyaSpan span, FreyaDiagCode code,
                               const char *message) {
    if (!vm->failed) {
        const char *file = NULL;
        runtime_error_anchor(vm, function, &span, &file);
        vm->diags->current_file = file;
        freya_diag_add(vm->arena, vm->diags, span, code, "%s",
                       message);
        vm->diags->current_file = NULL;
    }
    vm->failed = 1;
}

static void defer_push(FreyaVm *vm, FreyaValue closure,
                       size_t watermark, size_t locals_end,
                       size_t operand_base) {
    FreyaVmDefer *record;
    if (vm->defer_count == vm->defer_capacity) {
        vm->defer_capacity =
            vm->defer_capacity == 0 ? 8 : vm->defer_capacity * 2;
        vm->defers = (FreyaVmDefer *)freya_vm_xrealloc(
            vm->defers, vm->defer_capacity * sizeof *vm->defers);
    }
    record = &vm->defers[vm->defer_count++];
    record->closure = closure;
    record->watermark = watermark;
    record->locals_end = locals_end;
    record->operand_base = operand_base;
    record->owner = vm->frame_count;
    record->cleanup = -1;
    record->capture_count = 0;
}

void freya_vm_defer_push_segment(FreyaVm *vm, FreyaValue closure,
                                 size_t watermark,
                                 size_t locals_end,
                                 size_t operand_base) {
    defer_push(vm, closure, watermark, locals_end, operand_base);
}

void freya_vm_defer_push_inline(FreyaVm *vm, int32_t cleanup,
                                uint32_t capture_count,
                                size_t watermark,
                                size_t locals_end,
                                size_t operand_base) {
    FreyaVmDefer *record;
    uint32_t i;
    if (vm->defer_count == vm->defer_capacity) {
        vm->defer_capacity =
            vm->defer_capacity == 0 ? 8 : vm->defer_capacity * 2;
        vm->defers = (FreyaVmDefer *)freya_vm_xrealloc(
            vm->defers, vm->defer_capacity * sizeof *vm->defers);
    }
    record = &vm->defers[vm->defer_count++];
    record->closure = freya_value_void();
    record->watermark = watermark;
    record->locals_end = locals_end;
    record->operand_base = operand_base;
    record->owner = vm->frame_count;
    record->cleanup = cleanup;
    record->capture_count = capture_count;
    for (i = 0; i < capture_count; i++) {
        record->captures[i] =
            vm->stack[vm->stack_count - capture_count + i];
    }
    vm->stack_count -= capture_count;
}

/* The closure a record runs: itself in the closure form, or
   materialized from the inline captures at the point a
   consumer cannot bind them directly. The captures move
   into the closure array with their reference counts
   unchanged, exactly the closure registration built, so
   the call, its capture binding, and the closure release
   after it order as the closure form orders them. */
static FreyaValue defer_record_closure(FreyaVmDefer *record) {
    FreyaValue closure;
    uint32_t i;
    if (record->cleanup < 0) {
        return record->closure;
    }
    closure = freya_value_heap(FREYA_TYPE_FUNCTION,
                               record->capture_count + 1);
    closure.array->items[0] =
        freya_value_integer(record->cleanup);
    for (i = 0; i < record->capture_count; i++) {
        closure.array->items[i + 1] = record->captures[i];
        record->captures[i] = freya_value_void();
    }
    record->cleanup = -1;
    record->capture_count = 0;
    return closure;
}

FreyaValue freya_vm_defers_pack(FreyaVm *vm) {
    FreyaValue packed;
    size_t i;
    if (vm->defer_count == 0) {
        return freya_value_void();
    }
    packed = freya_value_array_raw(vm->defer_count * 2);
    for (i = 0; i < vm->defer_count; i++) {
        /* The packed form is closure/watermark pairs: an
           inline record materializes its closure here, at
           the suspend point, so the suspended frame and
           its drop finalizer see the closure form. */
        packed.array->items[i * 2] =
            defer_record_closure(&vm->defers[i]);
        packed.array->items[i * 2 + 1] =
            freya_value_integer((int64_t)vm->defers[i].watermark);
    }
    vm->defer_count = 0;
    return packed;
}

void freya_vm_defers_unpack_into(FreyaVm *vm, FreyaValue packed,
                                 FreyaVmDefer *scratch,
                                 size_t scratch_capacity) {
    size_t i;
    size_t count;
    vm->defers = scratch;
    vm->defer_count = 0;
    vm->defer_capacity = scratch_capacity;
    if (packed.kind != FREYA_TYPE_ARRAY ||
        packed.array->length == 0) {
        freya_value_release(packed);
        return;
    }
    count = packed.array->length / 2;
    if (count > scratch_capacity) {
        vm->defers = (FreyaVmDefer *)freya_vm_xrealloc(
            scratch, count * sizeof *vm->defers);
        vm->defer_capacity = count;
    }
    for (i = 0; i < count; i++) {
        vm->defers[i].closure = packed.array->items[i * 2];
        vm->defers[i].watermark =
            (size_t)packed.array->items[i * 2 + 1].integer_value;
        /* A suspended frame is the sole frame of its buffer
           at base 0, so its segment is the whole locals area
           the resumed frame names; the VM run path derives
           that bound from the frame, and SIZE_MAX keeps the
           segment paths from releasing past the stack. The
           owner is the resumed frame count the poll and pull
           wrappers install before any cleanup can run. */
        vm->defers[i].locals_end = (size_t)-1;
        vm->defers[i].operand_base = (size_t)-1;
        vm->defers[i].owner = 1;
        vm->defers[i].cleanup = -1;
        vm->defers[i].capture_count = 0;
        packed.array->items[i * 2] = freya_value_void();
    }
    vm->defer_count = count;
    freya_value_release(packed);
}

/* First-failure-wins outcome for a batch of cleanups. When the
   VM is already failing or exiting, every cleanup runs with
   the failure cleared and its own failure or exit is
   suppressed; the original diagnostic and exit code are
   restored after each cleanup. When a cleanup is the first to
   fail or exit, that outcome is recorded and the remaining
   cleanups run suppressed under it. */
typedef struct {
    int had_outcome;
    int exited;
    int exit_code;
    FreyaDiagMark diags_before;
} CleanupOutcome;

static void cleanup_outcome_begin(FreyaVm *vm,
                                  CleanupOutcome *outcome) {
    outcome->had_outcome = vm->failed || vm->exited;
    outcome->exited = vm->exited;
    outcome->exit_code = vm->exit_code;
    outcome->diags_before = freya_diag_mark(vm->diags);
}

static void cleanup_outcome_before(FreyaVm *vm,
                                   CleanupOutcome *outcome) {
    if (outcome->had_outcome) {
        vm->failed = 0;
        vm->exited = 0;
    }
}

static void cleanup_outcome_after(FreyaVm *vm,
                                  CleanupOutcome *outcome) {
    if (outcome->had_outcome) {
        vm->failed = 1;
        vm->exited = outcome->exited;
        vm->exit_code = outcome->exit_code;
        freya_diag_rollback(vm->arena, vm->diags,
                            outcome->diags_before);
    } else if (vm->failed || vm->exited) {
        outcome->had_outcome = 1;
        outcome->exited = vm->exited;
        outcome->exit_code = vm->exit_code;
        outcome->diags_before = freya_diag_mark(vm->diags);
    }
}


/* Unwinds frames a failed synchronous call left behind: its
   registered defers run suppressed under the failure, then
   frame locals and operands release and the stack truncates
   to the caller's height. Without this, a suppressed cleanup
   or callback failure would leave its frame on the VM stack
   and the next execute would resume it mid-expression. */
static void unwind_failed_call(FreyaVm *vm, size_t stop_frames,
                               size_t defer_floor,
                               size_t stack_floor, FreyaSpan span) {
    size_t i;
    if (vm->defer_count > defer_floor) {
        freya_vm_defer_run(vm, vm->defer_count - defer_floor,
                           span);
    }
    if (vm->frame_count > stop_frames) {
        vm->call_depth -= vm->frame_count - stop_frames;
        vm->frame_count = stop_frames;
    }
    /* Reverse order: operand temporaries first, then
       locals newest first, as a scope exit releases. */
    i = vm->stack_count;
    while (i > stack_floor) {
        FreyaValue old;
        i--;
        old = vm->stack[i];
        vm->stack[i] = freya_value_void();
        freya_value_release(old);
    }
    if (vm->stack_count > stack_floor) {
        vm->stack_count = stack_floor;
    }
    freya_vm_drain_finalizers(vm);
}

/* Runs one cleanup closure. The result is released; a failure
   is left in the VM for the outcome state machine. An
   asynchronous cleanup (DEFER AWAIT inside an asynchronous
   function) returns a future: drive it to completion here, as
   a nested block_on_task, so the awaited task is observed at
   scope exit and the outermost boundary settle does not run
   reentrantly under a cleanup.

   The synthesized cleanup invocation does not count toward
   the call depth: the depth is lent back for the call and
   restored after it, so a cleanup registered in the frame
   that hit the recursion limit still runs - the JIT splice
   runs the same body inline in that frame with no call at
   all - while every call the cleanup body itself makes
   counts against the depth the registering frame held, in
   the VM and the JIT alike. The cleanup frame itself is
   bounded by FREYA_MAX_FRAMES. An asynchronous cleanup's
   future is driven after the restore, so its poll accounts
   the depth exactly as it did before the lending. */
static void run_cleanup_closure(FreyaVm *vm, FreyaValue closure,
                                FreyaSpan span) {
    size_t stop = vm->frame_count;
    size_t defer_floor = vm->defer_count;
    size_t stack_floor = vm->stack_count;
    FreyaValue result = freya_value_void();
    int have_result = 0;
    int lent_depth = vm->call_depth > 0;
    if (lent_depth) {
        vm->call_depth--;
    }
    freya_vm_push(vm, closure);
    freya_vm_call_value(vm, 0, span);
    if (vm->frame_count > stop) {
        freya_vm_execute(vm, stop);
    }
    if (vm->failed || vm->exited) {
        unwind_failed_call(vm, stop, defer_floor, stack_floor,
                           span);
        if (lent_depth) {
            vm->call_depth++;
        }
        return;
    }
    if (lent_depth) {
        vm->call_depth++;
    }
    if (vm->frame_count == stop && stop == 0 &&
        vm->stack_count == stack_floor) {
        /* Outermost frame: the result is in vm->result. */
        result = vm->result;
        vm->result = freya_value_void();
        have_result = 1;
    } else if (vm->frame_count == stop && vm->stack_count > 0) {
        result = freya_vm_pop(vm);
        have_result = 1;
    }
    if (have_result) {
        if (result.kind == FREYA_TYPE_FUTURE ||
            result.kind == FREYA_TYPE_TASK) {
            vm->block_on_depth++;
            result = freya_vm_block_on(vm, result, span);
            vm->block_on_depth--;
        }
        freya_value_release(result);
        freya_vm_drain_finalizers(vm);
    }
}

/* The call depth a cleanup batch observes for one record.
   A batch unwinding several frames at once (the VM error
   unwind runs every frame's cleanups with the frames still
   live) must charge each cleanup the depth its registering
   frame held, not the ceiling depth the innermost frame
   reached: the JIT unwinds frame by frame through its call
   chain, so a cleanup below the top frame may call again
   there, and the VM batch matches it record by record.
   Records of the innermost frame, and segment records of a
   general frame, observe the current depth unchanged. The
   caller restores the batch depth after the loop; a nested
   batch inside a cleanup captures the effective depth as
   its own base. */
static void cleanup_batch_depth(FreyaVm *vm, size_t saved_depth,
                                size_t saved_frames,
                                size_t owner) {
    size_t above;
    if (owner >= saved_frames) {
        vm->call_depth = saved_depth;
        return;
    }
    above = saved_frames - owner;
    vm->call_depth =
        above < saved_depth ? saved_depth - above : 0;
}

void freya_vm_defer_run(FreyaVm *vm, size_t count, FreyaSpan span) {
    CleanupOutcome outcome;
    FreyaValue preserved = freya_value_void();
    int have_preserved = 0;
    size_t saved_depth = vm->call_depth;
    size_t saved_frames = vm->frame_count;
    cleanup_outcome_begin(vm, &outcome);
    if (count > vm->defer_count) {
        count = vm->defer_count;
    }
    /* Preserve only an operand above the current frame's
       locals (a return value). The top local itself must stay
       in its slot so the watermark release below can drop it
       in reverse declaration order; preserving it in a C variable
       would also unroot it during cleanup. */
    if (vm->frame_count > 0) {
        FreyaVmFrame *frame = &vm->frames[vm->frame_count - 1];
        have_preserved =
            vm->stack_count > frame->base + frame->function->max_locals;
    }
    if (have_preserved) {
        preserved = freya_vm_pop(vm);
    }
    while (count > 0) {
        FreyaVmDefer record = vm->defers[--vm->defer_count];
        count--;
        cleanup_batch_depth(vm, saved_depth, saved_frames,
                            record.owner);
        if (record.watermark != (size_t)-1) {
            /* Operand temporaries above the frame locals pop;
               local slots at or above the watermark void and
               release in reverse slot order without shrinking
               the stack below the frame's local area, which
               later instructions still address by slot. Slots
               are voided first so a synchronous collection
               never sees a stale edge. */
            size_t floor = record.watermark;
            size_t i;
            if (vm->frame_count > 0) {
                FreyaVmFrame *frame =
                    &vm->frames[vm->frame_count - 1];
                size_t locals_end =
                    frame->base + frame->function->max_locals;
                if (locals_end > floor) {
                    floor = locals_end;
                }
            }
            while (vm->stack_count > floor) {
                FreyaValue old = vm->stack[--vm->stack_count];
                cleanup_outcome_before(vm, &outcome);
                freya_value_release(old);
                freya_vm_drain_finalizers(vm);
                cleanup_outcome_after(vm, &outcome);
            }
            i = vm->stack_count;
            while (i > record.watermark) {
                FreyaValue old;
                i--;
                old = vm->stack[i];
                vm->stack[i] = freya_value_void();
                cleanup_outcome_before(vm, &outcome);
                freya_value_release(old);
                freya_vm_drain_finalizers(vm);
                cleanup_outcome_after(vm, &outcome);
            }
        }
        cleanup_outcome_before(vm, &outcome);
        run_cleanup_closure(vm, defer_record_closure(&record),
                            span);
        cleanup_outcome_after(vm, &outcome);
    }
    vm->call_depth = saved_depth;
    if (have_preserved) {
        freya_vm_push(vm, preserved);
    }
}

/* Releases the owned slots in [begin, end) in reverse
   order, voiding each before its release so a synchronous
   collection never sees a stale edge, draining queued
   finalizers after each release under the batch outcome.
   The range is capped at the stack count: a record whose
   segment bound a suspended frame rebuilt as SIZE_MAX
   releases only slots the buffer still owns. */
static void defer_release_range(FreyaVm *vm, size_t begin,
                                size_t end,
                                CleanupOutcome *outcome) {
    size_t i;
    if (end > vm->stack_count) {
        end = vm->stack_count;
    }
    i = end;
    while (i > begin) {
        FreyaValue old;
        i--;
        old = vm->stack[i];
        vm->stack[i] = freya_value_void();
        cleanup_outcome_before(vm, outcome);
        freya_value_release(old);
        freya_vm_drain_finalizers(vm);
        cleanup_outcome_after(vm, outcome);
    }
}

void freya_vm_defer_run_segment(FreyaVm *vm, size_t count,
                                FreyaSpan span) {
    CleanupOutcome outcome;
    size_t saved_depth = vm->call_depth;
    size_t saved_frames = vm->frame_count;
    cleanup_outcome_begin(vm, &outcome);
    if (count > vm->defer_count) {
        count = vm->defer_count;
    }
    while (count > 0) {
        FreyaVmDefer record = vm->defers[--vm->defer_count];
        count--;
        cleanup_batch_depth(vm, saved_depth, saved_frames,
                            record.owner);
        if (record.watermark != (size_t)-1) {
            defer_release_range(vm, record.watermark,
                                record.locals_end, &outcome);
        }
        cleanup_outcome_before(vm, &outcome);
        run_cleanup_closure(vm, defer_record_closure(&record),
                            span);
        cleanup_outcome_after(vm, &outcome);
    }
    vm->call_depth = saved_depth;
}

void freya_vm_defer_unwind_frame(FreyaVm *vm, size_t floor,
                                 size_t owned_top,
                                 FreyaSpan span) {
    CleanupOutcome outcome;
    size_t saved_depth = vm->call_depth;
    size_t saved_frames = vm->frame_count;
    cleanup_outcome_begin(vm, &outcome);
    if (owned_top > vm->stack_capacity) {
        owned_top = vm->stack_capacity;
    }
    vm->stack_count = owned_top;
    while (vm->defer_count > floor) {
        FreyaVmDefer record = vm->defers[--vm->defer_count];
        cleanup_batch_depth(vm, saved_depth, saved_frames,
                            record.owner);
        /* Operand temporaries of this segment and of every
           frame nested inside it sit at or above its
           operand base; they release before the cleanup,
           in reverse stack order, and the stack truncates
           to the base so the cleanup call and the outer
           records see exactly the operands the outer
           segment owns. A record rebuilt from a suspended
           frame names no operand base and releases none
           here; the remaining-slot release below covers
           its temporaries after the cleanup, as the saved
           stack release does. */
        if (record.operand_base != (size_t)-1 &&
            record.operand_base < owned_top) {
            defer_release_range(vm, record.operand_base,
                                owned_top, &outcome);
            owned_top = record.operand_base;
            vm->stack_count = owned_top;
        }
        if (record.watermark != (size_t)-1) {
            defer_release_range(vm, record.watermark,
                                record.locals_end, &outcome);
        }
        cleanup_outcome_before(vm, &outcome);
        run_cleanup_closure(vm, defer_record_closure(&record),
                            span);
        cleanup_outcome_after(vm, &outcome);
        /* The cleanup call restored the stack to the
           operand base it entered at; a cleanup that
           itself unwound through a general frame leaves
           the count there as well. */
        vm->stack_count = owned_top;
    }
    /* Every remaining owned slot releases in reverse order:
       locals below the innermost watermark, inline locals
       of segments no cleanup named, and the operands of
       the outermost segment, whose cleanup is an outer
       frame's record and runs after this frame is gone,
       exactly as the VM stack release interleaves them. */
    vm->call_depth = saved_depth;
    defer_release_range(vm, 0, owned_top, &outcome);
    vm->stack_count = 0;
}

void freya_vm_defer_run_all(FreyaVm *vm) {
    FreyaSpan span = freya_span_make(0, 0, 0, 0);
    if (vm->frame_count > 0) {
        const FreyaChunk *chunk =
            &vm->frames[vm->frame_count - 1].function->chunk;
        size_t ip = vm->frames[vm->frame_count - 1].ip;
        if (ip > 0 && ip <= chunk->count) {
            span = chunk->spans[ip - 1];
        }
    }
    freya_vm_defer_run(vm, vm->defer_count, span);
}

/* Runs deferred cleanups against a suspended frame's saved
   stack (a dropped generator, a cancelled task): locals at or
   above each record's watermark release in reverse order
   before its closure runs, then the remaining saved locals
   release in reverse order. The packed records' closure slots
   are voided; the caller releases both array shells. */
static void defer_run_saved(FreyaVm *vm, FreyaValue stack,
                            size_t stack_count, FreyaValue packed,
                            CleanupOutcome *outcome) {
    size_t count = 0;
    size_t i;
    if (packed.kind == FREYA_TYPE_ARRAY) {
        count = packed.array->length / 2;
    }
    i = count;
    while (i > 0) {
        FreyaValue closure;
        size_t watermark;
        size_t slot;
        i--;
        closure = packed.array->items[i * 2];
        watermark =
            (size_t)packed.array->items[i * 2 + 1].integer_value;
        packed.array->items[i * 2] = freya_value_void();
        if (watermark != (size_t)-1 && stack.kind == FREYA_TYPE_ARRAY) {
            slot = stack_count;
            while (slot > watermark) {
                FreyaValue old;
                slot--;
                old = stack.array->items[slot];
                stack.array->items[slot] = freya_value_void();
                cleanup_outcome_before(vm, outcome);
                freya_value_release(old);
                freya_vm_drain_finalizers(vm);
                cleanup_outcome_after(vm, outcome);
            }
        }
        cleanup_outcome_before(vm, outcome);
        run_cleanup_closure(vm, closure, freya_span_make(0, 0, 0, 0));
        cleanup_outcome_after(vm, outcome);
    }
    if (stack.kind == FREYA_TYPE_ARRAY) {
        size_t slot = stack_count;
        while (slot > 0) {
            FreyaValue old;
            slot--;
            old = stack.array->items[slot];
            stack.array->items[slot] = freya_value_void();
            cleanup_outcome_before(vm, outcome);
            freya_value_release(old);
            freya_vm_drain_finalizers(vm);
            cleanup_outcome_after(vm, outcome);
        }
    }
}

void freya_vm_defer_run_saved(FreyaVm *vm, FreyaValue stack,
                              size_t stack_count, FreyaValue packed) {
    CleanupOutcome outcome;
    cleanup_outcome_begin(vm, &outcome);
    defer_run_saved(vm, stack, stack_count, packed, &outcome);
}

/* Drains queued finalizers in queue order. A cleanup is
   Freya code whose own helpers and instructions reach safe
   points that drain again; without a floor, a finalizer
   queued before the running cleanup started would nest
   inside it and print its cleanup first, reversing the
   order the locals released in (generated code queues
   every scope release before its next helper, so this was
   the JIT's ordinary scope-exit order). The floor is the
   last sequence assigned when a cleanup starts: nested
   drains take only finalizers queued during that cleanup,
   so a generator dropped inside a cleanup still cleans
   up before the cleanup's next statement, and the outer
   drain then continues with the earlier queue in order. */
void freya_vm_drain_finalizers(FreyaVm *vm) {
    CleanupOutcome outcome;
    FreyaGeneratorFinalizer record;
    uint64_t floor = vm->finalizer_drain_floor;
    if (vm->cap_recovery) {
        freya_gc_discard_generator_finalizers(vm->program);
        return;
    }
    if (!freya_gc_has_generator_finalizer(vm->program)) {
        return;
    }
    cleanup_outcome_begin(vm, &outcome);
    while (freya_gc_take_generator_finalizer_after(
               vm->program, floor, &record)) {
        vm->finalizer_drain_floor =
            freya_gc_finalizer_sequence();
        defer_run_saved(vm, record.stack, record.stack_count,
                        record.defers, &outcome);
        cleanup_outcome_before(vm, &outcome);
        freya_value_release(record.defers);
        freya_value_release(record.stack);
        freya_value_release(record.waiting);
        freya_value_release(record.state);
        /* Releases above may have queued finalizers during
           this cleanup; they drain now, in order, before
           the outer queue continues. */
        freya_vm_drain_finalizers(vm);
        vm->finalizer_drain_floor = floor;
        cleanup_outcome_after(vm, &outcome);
    }
}

void freya_vm_collect_and_drain(FreyaVm *vm) {
    if (vm->cap_recovery) {
        freya_gc_discard_generator_finalizers(vm->program);
        freya_gc_collect();
        freya_gc_discard_generator_finalizers(vm->program);
        return;
    }
    for (;;) {
        freya_gc_collect();
        if (!freya_gc_has_generator_finalizer(vm->program)) {
            break;
        }
        freya_vm_drain_finalizers(vm);
    }
}

uint16_t freya_vm_read_u16(const FreyaChunk *chunk, size_t *ip) {
    uint16_t value = (uint16_t)(chunk->code[*ip] |
                                ((uint16_t)chunk->code[*ip + 1] << 8));
    *ip += 2;
    return value;
}

static int32_t read_i32(const FreyaChunk *chunk, size_t *ip) {
    uint32_t encoded = (uint32_t)chunk->code[*ip] |
                       ((uint32_t)chunk->code[*ip + 1] << 8) |
                       ((uint32_t)chunk->code[*ip + 2] << 16) |
                       ((uint32_t)chunk->code[*ip + 3] << 24);
    *ip += 4;
    return (int32_t)encoded;
}


int freya_vm_string_compare(const FreyaValue *left, const FreyaValue *right) {
    size_t shared = left->string->length < right->string->length
                        ? left->string->length
                        : right->string->length;
    int order = memcmp(left->string->data, right->string->data, shared);
    if (order != 0) {
        return order;
    }
    if (left->string->length < right->string->length) {
        return -1;
    }
    if (left->string->length > right->string->length) {
        return 1;
    }
    return 0;
}

int freya_vm_find_substring(const char *haystack,
                            size_t haystack_length,
                            const char *needle, size_t needle_length,
                            size_t from, size_t *at_out) {
    size_t last_start;
    size_t pos;
    if (needle_length == 0) {
        *at_out = from <= haystack_length ? from : haystack_length;
        return 1;
    }
    if (needle_length > haystack_length) return 0;
    last_start = haystack_length - needle_length;
    if (from > last_start) return 0;
    pos = from;
    /* memchr on the first byte is the fast path while that byte
       is rare. When it is frequent but the needle is not (a
       quote in JSON text, a run of the same byte), every hit is
       a failed memcmp and the scan degrades toward quadratic.
       Sixteen false hits inside 512 bytes switch the rest of
       the search to the first/last pair filter, whose pair is
       rare exactly when each byte alone is not. */
    {
        size_t false_hits = 0;
        while (pos <= last_start) {
            const char *hit =
                (const char *)memchr(haystack + pos, needle[0],
                                     last_start - pos + 1);
            if (hit == NULL) return 0;
            if (memcmp(hit, needle, needle_length) == 0) {
                *at_out = (size_t)(hit - haystack);
                return 1;
            }
            pos = (size_t)(hit - haystack) + 1;
            if (needle_length >= 2 && ++false_hits == 16 &&
                pos - from < 512) {
                unsigned pair =
                    (unsigned char)needle[0] |
                    ((unsigned)(unsigned char)
                         needle[needle_length - 1]
                     << 8);
                while (pos <= last_start) {
                    size_t at = freya_find_pair(
                        haystack, haystack_length, pair, pos,
                        needle_length - 1);
                    if (at == (size_t)-1 || at > last_start) {
                        return 0;
                    }
                    if (memcmp(haystack + at, needle,
                               needle_length) == 0) {
                        *at_out = at;
                        return 1;
                    }
                    pos = at + 1;
                }
                return 0;
            }
        }
    }
    return 0;
}


int freya_vm_enter_function(FreyaVm *vm, size_t index, size_t argc,
                            FreyaValue *closure_env,
                            size_t writeback_slot,
                            FreyaValue *writeback_value, FreyaSpan span) {
    const FreyaCompiledFunction *callee = &vm->program->functions[index];
    FreyaVmFrame *next;
    size_t i;
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH ||
        vm->frame_count >= FREYA_MAX_FRAMES) {
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_RECURSION,
                               "recursion limit exceeded (256 nested calls)");
        return 0;
    }
    vm->call_counts[index]++;
    if (callee->is_async) {
        /* Calling an async function never runs its body: it
           packages arguments and captures as a pending Future.
           The body runs when the event loop polls it. */
        freya_vm_make_future(vm, index, argc, closure_env);
        return 1;
    }
    if (callee->is_foreign) {
        freya_vm_call_extern(vm, index, argc, span);
        return 1;
    }
    if (callee->is_native) {
        freya_vm_call_native(vm, index, argc, span);
        return 1;
    }
    if (callee->is_generator) {
        /* Calling a generator never runs its body: it packages
           the arguments (and captures) as a suspended Iterator
           value. The body compiles on the general path once
           pulls make it hot; see vm_generator.c. */
        freya_vm_make_generator(vm, index, argc, closure_env);
        return 1;
    }
    if (vm->jit_state[index] == 0) {
        freya_vm_maybe_compile(vm, index);
    }
    if (vm->jit_cache[index].kind == FREYA_JIT_GENERAL) {
        FreyaValue value = freya_vm_invoke_general(vm, index, argc, closure_env,
                                          writeback_slot,
                                          writeback_value);
        freya_vm_push(vm, value);
        return 1;
    }
    if (vm->jit_cache[index].kind == FREYA_JIT_SCALAR &&
        callee->capture_count == 0) {
        {
            int64_t args_buffer[16];
            int64_t *args = argc <= 16
                                ? args_buffer
                                : (int64_t *)freya_vm_xrealloc(
                                      NULL, argc * sizeof *args);
            int64_t bits;
            for (i = 0; i < argc; i++) {
                args[i] = vm->options.jit->value_bits(
                    vm->stack[vm->stack_count - argc + i]);
            }
            for (i = 0; i < argc; i++) {
                freya_value_release(freya_vm_pop(vm));
            }
            bits = freya_vm_invoke_native(vm, index, args);
            if (args != args_buffer) {
                free(args);
            }
            if (!vm->failed) {
                freya_vm_push(vm, vm->options.jit->bits_value(callee->return_kind, bits));
            } else {
                freya_vm_push(vm, freya_value_void());
            }
            return 1;
        }
    }
    freya_vm_ensure_stack(vm, callee->max_locals + 64);
    next = &vm->frames[vm->frame_count++];
    vm->call_depth++;
    next->function = callee;
    next->ip = 0;
    next->base = vm->stack_count - argc;
    next->writeback_slot = writeback_slot;
    next->writeback_value = writeback_value;
    if (closure_env != NULL) {
        for (i = 0; i < callee->capture_count; i++) {
            freya_vm_push(vm, freya_value_retain(closure_env->array->items[i + 1]));
        }
    }
    while (vm->stack_count < next->base + callee->max_locals) {
        freya_vm_push(vm, freya_value_void());
    }
    return 1;
}

FreyaValue freya_vm_call_sync(FreyaVm *vm, size_t index, FreyaValue *args,
                              size_t argc, FreyaValue *closure_env,
                              FreyaValue *writeback_value, FreyaSpan span) {
    size_t saved_frames = vm->frame_count;
    size_t defer_floor = vm->defer_count;
    size_t stack_floor = vm->stack_count;
    size_t i;
    for (i = 0; i < argc; i++) {
        freya_vm_push(vm, args[i]);
    }
    if (!freya_vm_enter_function(vm, index, argc, closure_env, (size_t)-1,
                                 writeback_value, span)) {
        for (i = 0; i < argc; i++) {
            freya_value_release(freya_vm_pop(vm));
        }
        return freya_value_void();
    }
    if (vm->frame_count > saved_frames) {
        int outermost = saved_frames == 0;
        freya_vm_execute(vm, saved_frames);
        if (!vm->failed && !vm->exited && outermost) {
            /* The outermost RETURN records its value in
               vm->result instead of pushing it; a caller
               with no VM frame (scalar JIT code, a host
               callback) reads it from there. */
            FreyaValue result = vm->result;
            vm->result = freya_value_void();
            return result;
        }
    }
    if (vm->failed || vm->exited) {
        unwind_failed_call(vm, saved_frames, defer_floor,
                           stack_floor, span);
        return freya_value_void();
    }
    return freya_vm_pop(vm);
}

FreyaValue freya_vm_call_closure_sync(FreyaVm *vm, FreyaValue closure,
                                      FreyaValue *args, size_t argc,
                                      FreyaSpan span) {
    size_t index = (size_t)closure.array->items[0].integer_value;
    return freya_vm_call_sync(vm, index, args, argc, &closure, NULL, span);
}

static inline void exec_call(FreyaVm *vm, FreyaVmFrame *frame,
                             const FreyaChunk *chunk, FreyaSpan span,
                             int is_method) {
    uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
    uint16_t writeback = is_method ? freya_vm_read_u16(chunk, &frame->ip)
                                   : 0xFFFFu;
    freya_vm_enter_function(vm, index, argc, NULL,
                            writeback == 0xFFFFu ? (size_t)-1 : writeback,
                            NULL, span);
}


int freya_vm_has_capability(FreyaVm *vm, unsigned capability, FreyaSpan span,
                            const char *what) {
    if ((vm->capabilities & capability) != 0) {
        return 1;
    }
    {
        char message[192];
        snprintf(message, sizeof message,
                 "%s is disabled by the embedding capability sandbox",
                 what);
        freya_vm_runtime_error(vm, span, FREYA_DIAG_BUILD_SANDBOX, message);
    }
    return 0;
}

void freya_vm_execute(FreyaVm *vm, size_t stop_frame_count) {
    while (vm->frame_count > stop_frame_count && !vm->failed &&
           !vm->suspended) {
        FreyaVmFrame *frame = &vm->frames[vm->frame_count - 1];
        const FreyaChunk *chunk = &frame->function->chunk;
        size_t offset = frame->ip;
        FreyaSpan span = chunk->spans[offset];
        FreyaOpcode opcode;
        if (vm->options.debug_hook != NULL &&
            (frame->function != vm->debug_last_function ||
             span.line != vm->debug_last_line ||
             vm->frame_count != vm->debug_last_depth)) {
            FreyaDebugEvent event;
            vm->debug_last_function = frame->function;
            vm->debug_last_line = span.line;
            vm->debug_last_depth = vm->frame_count;
            event.function_name = frame->function->name;
            event.file = frame->function->file;
            event.line = span.line;
            event.column = span.column;
            event.depth = vm->frame_count;
            event.locals = vm->stack + frame->base;
            event.local_count = frame->function->max_locals;
            event.debug_locals = frame->function->debug_locals;
            event.debug_local_count =
                frame->function->debug_local_count;
            event.ip = offset;
            if (vm->options.debug_hook(vm->options.debug_userdata,
                                       &event)) {
                vm->exited = 1;
                vm->exit_code = 0;
                vm->failed = 1;
                return;
            }
            /* The hook may have run Freya code of its own in a
               future extension; re-read the frame. */
            frame = &vm->frames[vm->frame_count - 1];
            chunk = &frame->function->chunk;
            offset = frame->ip;
            span = chunk->spans[offset];
        }
        if (vm->budget_remaining != (size_t)-1) {
            if (vm->budget_remaining == 0) {
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_RESOURCE,
                    "instruction budget exceeded (embedding sandbox)");
                return;
            }
            vm->budget_remaining--;
        }
        opcode = (FreyaOpcode)chunk->code[frame->ip++];
        switch (opcode) {
        case FREYA_OPCODE_CONST: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_push(vm, freya_value_retain(chunk->constants[index]));
            break;
        }
        case FREYA_OPCODE_VOID:
            freya_vm_push(vm, freya_value_void());
            break;
        case FREYA_OPCODE_TRUE:
            freya_vm_push(vm, freya_value_boolean(1));
            break;
        case FREYA_OPCODE_FALSE:
            freya_vm_push(vm, freya_value_boolean(0));
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue value = vm->stack[frame->base + slot];
            while (value.kind == FREYA_TYPE_CELL ||
                   value.kind == FREYA_TYPE_REFERENCE) {
                value = value.array->items[0];
            }
            freya_vm_push(vm, freya_value_retain(value));
            break;
        }
        case FREYA_OPCODE_LOAD_RAW_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_push(vm, freya_value_retain(vm->stack[frame->base + slot]));
            break;
        }
        case FREYA_OPCODE_TAKE_LOCAL: {
            /* Move a plain local onto the stack, leaving
               void behind, instead of retaining a copy the
               caller then releases from the slot. A slot
               holding a capture or reference cell is shared
               with closures or aliases, so it keeps its
               pointee and the load retains a copy, exactly
               as LOAD_LOCAL does. The compiler emits this
               for a plain local method receiver moving into
               the call, and the JIT splice exit emits it
               for the method writeback. */
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue *source = &vm->stack[frame->base + slot];
            if (source->kind == FREYA_TYPE_CELL ||
                source->kind == FREYA_TYPE_REFERENCE) {
                FreyaValue value = *source;
                while (value.kind == FREYA_TYPE_CELL ||
                       value.kind == FREYA_TYPE_REFERENCE) {
                    value = value.array->items[0];
                }
                freya_vm_push(vm, freya_value_retain(value));
            } else {
                FreyaValue value = *source;
                *source = freya_value_void();
                freya_vm_push(vm, value);
            }
            break;
        }
        case FREYA_OPCODE_MAKE_CELL: {
            FreyaValue value = freya_vm_pop(vm);
            FreyaValue cell = freya_value_heap(FREYA_TYPE_CELL, 1);
            cell.array->items[0] = value;
            freya_vm_push(vm, cell);
            break;
        }
        case FREYA_OPCODE_MAKE_REFERENCE:
            freya_vm_op_make_reference(vm);
            break;
        case FREYA_OPCODE_DEREF_REFERENCE:
            freya_vm_op_deref_reference(vm);
            break;
        case FREYA_OPCODE_EQ_IDENTITY:
        case FREYA_OPCODE_NE_IDENTITY:
            freya_vm_op_identity(vm, opcode);
            break;
        case FREYA_OPCODE_STORE_LOCAL:
        case FREYA_OPCODE_STORE_RAW_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_op_store_local(
                vm, frame->base, slot,
                opcode == FREYA_OPCODE_STORE_RAW_LOCAL, span);
            break;
        }
        case FREYA_OPCODE_RELEASE_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue old = vm->stack[frame->base + slot];
            vm->stack[frame->base + slot] = freya_value_void();
            freya_value_release(old);
            break;
        }
        case FREYA_OPCODE_INC_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue *target = &vm->stack[frame->base + slot];
            while (target->kind == FREYA_TYPE_CELL ||
                   target->kind == FREYA_TYPE_REFERENCE) {
                target = &target->array->items[0];
            }
            target->integer_value++;
            break;
        }
        case FREYA_OPCODE_POP:
            freya_value_release(freya_vm_pop(vm));
            break;
        case FREYA_OPCODE_DUP:
            freya_vm_push(vm, freya_value_retain(vm->stack[vm->stack_count - 1]));
            break;
        case FREYA_OPCODE_ADD_INTEGER:
        case FREYA_OPCODE_SUB_INTEGER:
        case FREYA_OPCODE_MUL_INTEGER:
        case FREYA_OPCODE_DIV_INTEGER:
        case FREYA_OPCODE_MOD_INTEGER:
        case FREYA_OPCODE_NEG_INTEGER:
        case FREYA_OPCODE_BIT_AND_INTEGER:
        case FREYA_OPCODE_BIT_OR_INTEGER:
        case FREYA_OPCODE_BIT_XOR_INTEGER:
        case FREYA_OPCODE_BIT_NOT_INTEGER:
        case FREYA_OPCODE_SHL_INTEGER:
        case FREYA_OPCODE_SHR_INTEGER:
        case FREYA_OPCODE_POW_INTEGER:
        case FREYA_OPCODE_FLOOR_DIV_INTEGER:
            freya_vm_op_integer_arithmetic(vm, opcode, span);
            break;
        case FREYA_OPCODE_ADD_FLOAT:
        case FREYA_OPCODE_SUB_FLOAT:
        case FREYA_OPCODE_MUL_FLOAT:
        case FREYA_OPCODE_DIV_FLOAT:
        case FREYA_OPCODE_NEG_FLOAT:
        case FREYA_OPCODE_POW_FLOAT:
        case FREYA_OPCODE_FLOOR_DIV_FLOAT:
            freya_vm_op_float_arithmetic(vm, opcode, span);
            break;
        case FREYA_OPCODE_REPEAT_STRING:
            freya_vm_op_repeat_string(vm, span);
            break;
        case FREYA_OPCODE_CONTAINS_INTEGER:
        case FREYA_OPCODE_CONTAINS_FLOAT:
        case FREYA_OPCODE_CONTAINS_BOOLEAN:
        case FREYA_OPCODE_CONTAINS_STRING:
        case FREYA_OPCODE_CONTAINS_ENUM:
        case FREYA_OPCODE_CONTAINS_RANGE:
        case FREYA_OPCODE_CONTAINS_TUPLE:
        case FREYA_OPCODE_SUBSTRING:
        case FREYA_OPCODE_IN_RANGE:
            freya_vm_op_contains(vm, opcode);
            break;
        case FREYA_OPCODE_SLICE_ARRAY:
        case FREYA_OPCODE_SLICE_STRING:
            freya_vm_op_slice(vm, chunk->code[frame->ip++], span,
                              opcode == FREYA_OPCODE_SLICE_STRING);
            break;
        case FREYA_OPCODE_BUILD_RANGE: {
            uint8_t inclusive = chunk->code[frame->ip++];
            FreyaValue end = freya_vm_pop(vm);
            FreyaValue start = freya_vm_pop(vm);
            freya_vm_push(vm, freya_value_range(start.integer_value, end.integer_value,
                                       inclusive));
            break;
        }
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE: {
            FreyaValue range = freya_vm_pop(vm);
            if (opcode == FREYA_OPCODE_RANGE_START) {
                freya_vm_push(vm, freya_value_integer(range.range_start));
            } else if (opcode == FREYA_OPCODE_RANGE_END) {
                freya_vm_push(vm, freya_value_integer(range.range_end));
            } else {
                freya_vm_push(vm, freya_value_boolean(range.range_inclusive));
            }
            break;
        }
        case FREYA_OPCODE_BUILD_ENUM: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t variant = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_op_build_enum(vm, index, variant);
            break;
        }
        case FREYA_OPCODE_ENUM_TAG:
            freya_vm_op_enum_tag(vm);
            break;
        case FREYA_OPCODE_ENUM_PAYLOAD:
            freya_vm_op_enum_payload(vm);
            break;
        case FREYA_OPCODE_CONCAT: {
            /* Copy-on-write for s += x (and s = s + x): when the
               next instruction stores the result straight back
               into the local the left operand came from, and the
               left string's only owners are that local (or its
               captured mutable-variable cell slot) and the operand temporary
               (refcount 2), no alias can observe an in-place
               append. Release the local's reference first so the
               append sees a uniquely owned temporary; the store
               that follows writes the result into the voided
               slot. Any alias makes the refcount 3 or more and
               the concat copies, as documented. */
            if (frame->ip + 2 < chunk->count &&
                chunk->code[frame->ip] == FREYA_OPCODE_STORE_LOCAL &&
                vm->stack_count >= 2) {
                uint16_t slot = (uint16_t)(
                    chunk->code[frame->ip + 1] |
                    ((uint16_t)chunk->code[frame->ip + 2] << 8));
                FreyaValue left = vm->stack[vm->stack_count - 2];
                FreyaValue *target = &vm->stack[frame->base + slot];
                FreyaValue *held = target;
                while (held->kind == FREYA_TYPE_CELL ||
                       held->kind == FREYA_TYPE_REFERENCE) {
                    held = &held->array->items[0];
                }
                if (left.kind == FREYA_TYPE_STRING &&
                    left.string->refcount == 2 &&
                    held->kind == FREYA_TYPE_STRING &&
                    held->string == left.string) {
                    *held = freya_value_void();
                    freya_value_release(left);
                }
            }
            freya_vm_op_concat(vm);
            break;
        }
        case FREYA_OPCODE_NOT: {
            FreyaValue operand = freya_vm_pop(vm);
            freya_vm_push(vm, freya_value_boolean(!operand.boolean_value));
            break;
        }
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
            freya_vm_op_comparison(vm, opcode);
            break;
        case FREYA_OPCODE_JUMP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            frame->ip = (size_t)((int64_t)frame->ip + jump);
            freya_vm_osr_back_edge(vm, jump);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE: {
            int32_t jump = read_i32(chunk, &frame->ip);
            FreyaValue condition = freya_vm_pop(vm);
            if (!condition.boolean_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
                freya_vm_osr_back_edge(vm, jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (!vm->stack[vm->stack_count - 1].boolean_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
                freya_vm_osr_back_edge(vm, jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (vm->stack[vm->stack_count - 1].boolean_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
                freya_vm_osr_back_edge(vm, jump);
            }
            break;
        }
        case FREYA_OPCODE_CALL:
            exec_call(vm, frame, chunk, span, 0);
            break;
        case FREYA_OPCODE_CALL_METHOD:
            exec_call(vm, frame, chunk, span, 1);
            break;
        case FREYA_OPCODE_CALL_BUILTIN: {
            FreyaBuiltin builtin = (FreyaBuiltin)chunk->code[frame->ip++];
            size_t argc = chunk->code[frame->ip++];
            freya_vm_call_builtin(vm, builtin, argc, span);
            break;
        }
        case FREYA_OPCODE_MAKE_CLOSURE: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t captures = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_make_closure(vm, index, captures);
            break;
        }
        case FREYA_OPCODE_CALL_VALUE:
            freya_vm_call_value(
                vm, freya_vm_read_u16(chunk, &frame->ip), span);
            break;
        case FREYA_OPCODE_MAKE_ITERATOR: {
            uint8_t kind = chunk->code[frame->ip++];
            uint16_t aux = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_make_iterator(vm, kind, aux);
            break;
        }
        case FREYA_OPCODE_ITER_NEXT:
            freya_vm_iter_next_op(
                vm, freya_vm_read_u16(chunk, &frame->ip), span);
            break;
        case FREYA_OPCODE_CALL_CORE_METHOD: {
            FreyaCoreMethod method =
                (FreyaCoreMethod)freya_vm_read_u16(chunk, &frame->ip);
            uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t writeback = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t aux = freya_vm_read_u16(chunk, &frame->ip);
            FreyaSortPlaceOperands place;
            const FreyaSortPlaceOperands *place_ptr = NULL;
            if (aux & FREYA_CORE_AUX_SORT_PLACE) {
                frame->ip += freya_vm_decode_sort_place(
                    chunk, frame->ip, &place);
                place_ptr = &place;
            }
            freya_vm_call_core_method(vm, frame, method, argc,
                                      writeback, aux, place_ptr,
                                      span);
            break;
        }
        case FREYA_OPCODE_MAKE_DYNAMIC: {
            uint8_t mode = chunk->code[frame->ip++];
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_make_dynamic(vm, mode, chunk, frame->ip, count);
            frame->ip += (size_t)count * 2;
            break;
        }
        case FREYA_OPCODE_CALL_DYNAMIC: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
            uint8_t mutable_self = chunk->code[frame->ip++];
            freya_vm_call_dynamic(vm, slot, argc, mutable_self, span);
            break;
        }
        case FREYA_OPCODE_CALL_STD: {
            FreyaStdFn id = (FreyaStdFn)chunk->code[frame->ip++];
            size_t argc = chunk->code[frame->ip++];
            size_t enum_index = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_call_std(vm, id, argc, enum_index, span);
            break;
        }
        case FREYA_OPCODE_TO_STRING_INTEGER:
        case FREYA_OPCODE_TO_STRING_FLOAT:
        case FREYA_OPCODE_TO_STRING_BOOLEAN:
        case FREYA_OPCODE_TO_STRING_CHARACTER:
            freya_vm_to_string(vm, opcode);
            break;
        case FREYA_OPCODE_BUILD_COLLECTION: {
            uint8_t is_map = chunk->code[frame->ip++];
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_build_collection(vm, is_map, count);
            break;
        }
        case FREYA_OPCODE_EQ_COLLECTION:
        case FREYA_OPCODE_CONTAINS_COLLECTION:
            freya_vm_op_collection_compare(vm, opcode);
            break;
        case FREYA_OPCODE_FORMAT_VALUE: {
            uint16_t width = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t precision = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_format_value(vm, width, precision);
            break;
        }
        case FREYA_OPCODE_BUILD_STRING: {
            size_t operands = frame->ip;
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            frame->ip += ((size_t)count + 1) * 2 + (size_t)count * 4;
            freya_vm_build_string(vm, chunk, operands, span);
            break;
        }
        case FREYA_OPCODE_RETURN: {
            FreyaValue value = freya_vm_pop(vm);
            size_t i;
            /* The writeback target can be a heap slot (iterator or
               dynamic state, a cell): move self there before
               releasing the old value, which can collect
               synchronously. A self slot shared through a
               capture or reference cell copies instead; see
               freya_vm_writeback_self. */
            if (frame->writeback_value != NULL) {
                freya_vm_writeback_self(vm, &vm->stack[frame->base],
                                        frame->writeback_value,
                                        span);
            } else if (frame->writeback_slot != (size_t)-1 &&
                       vm->frame_count > 1) {
                FreyaVmFrame *caller = &vm->frames[vm->frame_count - 2];
                freya_vm_writeback_self(
                    vm, &vm->stack[frame->base],
                    &vm->stack[caller->base +
                               frame->writeback_slot],
                    span);
            }
            /* A session chunk frame keeps its locals: extract
               them for the caller instead of releasing them, so
               session bindings survive the input. The slots are
               voided, and the release loop below then only
               releases operand-stack temporaries. */
            if (vm->session_frame && vm->frame_count == 1 &&
                vm->session_locals == NULL) {
                size_t count = frame->function->max_locals;
                vm->session_locals = (FreyaValue *)freya_vm_xrealloc(
                    NULL, (count == 0 ? 1 : count) *
                              sizeof *vm->session_locals);
                for (i = 0; i < count; i++) {
                    vm->session_locals[i] =
                        vm->stack[frame->base + i];
                    vm->stack[frame->base + i] = freya_value_void();
                }
                vm->session_local_count = count;
            }
            /* Release locals and any operand-stack temporaries the
               frame still holds below the return value. The ? early
               return can fire mid-expression, with earlier operands
               still on the stack; they are owned by this frame. */
            i = vm->stack_count;
            while (i > frame->base) {
                FreyaValue old;
                i--;
                old = vm->stack[i];
                vm->stack[i] = freya_value_void();
                freya_value_release(old);
            }
            vm->stack_count = frame->base;
            vm->frame_count--;
            vm->call_depth--;
            if (vm->frame_count == 0) {
                vm->result = value;
            } else {
                freya_vm_push(vm, value);
            }
            break;
        }
        case FREYA_OPCODE_BUILD_ARRAY:
            freya_vm_op_build_array(
                vm, freya_vm_read_u16(chunk, &frame->ip));
            break;
        case FREYA_OPCODE_BUILD_STRUCT: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_op_build_struct(vm, chunk, frame->ip, index,
                                     count);
            frame->ip += (size_t)count * 2;
            break;
        }
        case FREYA_OPCODE_BUILD_STRUCT_FUSED: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t fused = freya_bytecode_read_u16(
                chunk, frame->ip + (size_t)count * 2);
            freya_vm_op_build_struct_fused(vm, chunk, frame->ip,
                                           index, count);
            frame->ip += (size_t)count * 2 + 2 + (size_t)fused * 6;
            break;
        }
        case FREYA_OPCODE_BUILD_TUPLE:
            freya_vm_op_build_tuple(
                vm, freya_vm_read_u16(chunk, &frame->ip));
            break;
        case FREYA_OPCODE_BUILD_TUPLE_FUSED: {
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t fused =
                freya_bytecode_read_u16(chunk, frame->ip);
            freya_vm_op_build_tuple_fused(vm, chunk, frame->ip,
                                          count);
            frame->ip += 2 + (size_t)fused * 6;
            break;
        }
        case FREYA_OPCODE_BUILD_ARRAY_FUSED: {
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t fused =
                freya_bytecode_read_u16(chunk, frame->ip);
            freya_vm_op_build_array_fused(vm, chunk, frame->ip,
                                          count);
            frame->ip += 2 + (size_t)fused * 6;
            break;
        }
        case FREYA_OPCODE_BUILD_ENUM_FUSED: {
            uint16_t index = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t variant =
                freya_vm_read_u16(chunk, &frame->ip);
            uint16_t struct_index =
                freya_bytecode_read_u16(chunk, frame->ip);
            uint16_t count =
                freya_bytecode_read_u16(chunk, frame->ip + 2);
            size_t fields =
                struct_index == 0xFFFFu ? 0 : (size_t)count * 2;
            uint16_t fused = freya_bytecode_read_u16(
                chunk, frame->ip + 4 + fields);
            freya_vm_op_build_enum_fused(vm, chunk, frame->ip,
                                         index, variant);
            frame->ip += 6 + fields + (size_t)fused * 6;
            break;
        }
        case FREYA_OPCODE_INDEX_LOAD:
            freya_vm_op_index_load(vm, span);
            break;
        case FREYA_OPCODE_MAP_GET_OR_PROBE:
            freya_vm_op_map_get_or_probe(vm);
            break;
        case FREYA_OPCODE_MAP_GET_OR_SELECT:
            freya_vm_op_map_get_or_select(vm);
            break;
        case FREYA_OPCODE_FIELD_LOAD:
            freya_vm_op_field_load(
                vm, freya_vm_read_u16(chunk, &frame->ip));
            break;
        case FREYA_OPCODE_STORE_PATH:
        case FREYA_OPCODE_STORE_PATH_RAW:
        case FREYA_OPCODE_LOAD_REFERENCE_PATH:
        case FREYA_OPCODE_LOAD_PATH:
        case FREYA_OPCODE_TAKE_PATH:
        case FREYA_OPCODE_ENUM_TAG_PATH: {
            uint16_t root = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t steps = freya_vm_read_u16(chunk, &frame->ip);
            if (opcode == FREYA_OPCODE_STORE_PATH) {
                freya_vm_op_store_path(vm, frame->base, chunk,
                                       frame->ip, root, steps, span);
            } else if (opcode == FREYA_OPCODE_STORE_PATH_RAW) {
                freya_vm_op_store_path_raw(vm, frame->base, chunk,
                                           frame->ip, root, steps,
                                           span);
            } else if (opcode == FREYA_OPCODE_LOAD_PATH) {
                freya_vm_op_load_path(vm, frame->base, chunk,
                                      frame->ip, root, steps, span);
            } else if (opcode == FREYA_OPCODE_TAKE_PATH) {
                freya_vm_op_take_path(vm, frame->base, chunk,
                                      frame->ip, root, steps, span);
            } else if (opcode == FREYA_OPCODE_ENUM_TAG_PATH) {
                freya_vm_op_enum_tag_path(vm, frame->base, chunk,
                                          frame->ip, root, steps,
                                          span);
            } else {
                freya_vm_op_load_reference_path(
                    vm, frame->base, chunk, frame->ip, root, steps,
                    span);
            }
            frame->ip += (size_t)steps * 3;
            break;
        }
        case FREYA_OPCODE_AWAIT: {
            FreyaValue future = freya_vm_pop(vm);
            if (vm->frame_count != 1 || !frame->function->is_async) {
                freya_value_release(future);
                freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
                                       "await outside an asynchronous function");
            } else if (future.kind != FREYA_TYPE_FUTURE &&
                       future.kind != FREYA_TYPE_TASK) {
                freya_value_release(future);
                freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
                                       "await of a non-future value");
            } else {
                int64_t state = future.array->items[0].integer_value;
                if (state == 3) { /* ready */
                    FreyaValue result =
                        freya_value_retain(future.array->items[5]);
                    freya_vm_task_observe(future);
                    freya_value_release(future);
                    freya_vm_push(vm, result);
                } else if (state == 4 || state == 5) {
                    /* Failed or cancelled: re-raise at the await
                       point with the stored message. */
                    char message[512];
                    FreyaValue error = future.array->items[5];
                    if (error.kind == FREYA_TYPE_STRING) {
                        size_t length = error.string->length;
                        if (length >= sizeof message) {
                            length = sizeof message - 1;
                        }
                        memcpy(message, error.string->data, length);
                        message[length] = '\0';
                    } else {
                        snprintf(message, sizeof message,
                                 "awaited task was cancelled");
                    }
                    freya_vm_task_observe(future);
                    freya_value_release(future);
                    freya_vm_runtime_error(vm, span,
                        FREYA_DIAG_RUNTIME_CONCURRENCY, message);
                    freya_vm_push(vm, freya_value_void());
                } else if (freya_vm_future_eager_channel_poll(
                               vm, future, span)) {
                    /* A channel transfer that could proceed
                       completed at the await point, in FIFO
                       order, without suspending this frame. */
                    FreyaValue result =
                        freya_value_retain(future.array->items[5]);
                    freya_vm_task_observe(future);
                    freya_value_release(future);
                    freya_vm_push(vm, result);
                } else {
                    /* Suspend: the poll wrapper records the wait
                       and resumes with the result pushed. */
                    vm->yield_value = future;
                    vm->suspended = 1;
                }
            }
            break;
        }
        case FREYA_OPCODE_YIELD:
            if (vm->frame_count != 1 ||
                !frame->function->is_generator) {
                /* The checker only emits YIELD in a generator body,
                   where the generator frame is the sole frame at a
                   statement boundary. Anything else is corrupt
                   bytecode, never a user program. */
                freya_value_release(freya_vm_pop(vm));
                freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
                                       "yield outside a generator");
            } else {
                vm->yield_value = freya_vm_pop(vm);
                vm->suspended = 1;
            }
            break;
        case FREYA_OPCODE_DEFER_PUSH: {
            uint16_t watermark = freya_vm_read_u16(chunk, &frame->ip);
            size_t absolute =
                vm->session_frame && vm->frame_count == 1
                    ? (size_t)-1
                    : frame->base + watermark;
            size_t locals_end =
                frame->base + frame->function->max_locals;
            defer_push(vm, freya_vm_pop(vm), absolute, locals_end,
                       locals_end);
            break;
        }
        case FREYA_OPCODE_DEFER_RUN:
            freya_vm_defer_run(
                vm, freya_vm_read_u16(chunk, &frame->ip), span);
            break;
        case FREYA_OPCODE_COUNT:
        default:
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_INVALID, "invalid bytecode instruction");
            break;
        }
        /* Generator-drop finalizers run between instructions:
           a drop in the instruction just executed (a store, a
           scope release, a consuming core method, a return)
           cleans up before the next instruction observes the
           program, and a cleanup failure or exit unwinds from
           exactly this point. The pending count is checked
           inline so the common empty-queue instruction pays
           no call; when anything is queued the drain runs
           here, at the same point as before. */
        if (freya_gc_finalizers_pending()) {
            freya_vm_drain_finalizers(vm);
        }
    }
}

/* One VM instance runs one entry function for an ordinary program,
   or setup + test + teardown for a native test. Each test gets a
   fresh VM, so no state (stack, RNG, JIT call counts, failure
   flags) leaks between tests. */
/* Memory-cap handler: longjmp to the recovery point armed by
   freya_vm_call_function, which unwinds and finishes the VM.
   The heap graph is consistent at the breach (the allocation
   that crossed the cap was not linked in), so unwinding is
   safe; the embedding VM is still poisoned afterwards because
   accounted bytes no longer describe the heap exactly. */
