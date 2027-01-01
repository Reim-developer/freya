#include "vm/internal.h"

#include "freya/gc.h"

#include <stdlib.h>
#include <string.h>

/* Generated code carries no UBSan function-type metadata; see
   the same opt-out in vm.c. */
#if defined(__clang__)
#define FREYA_CALLS_GENERATED_CODE \
    __attribute__((no_sanitize("function")))
#else
#define FREYA_CALLS_GENERATED_CODE
#endif

/* Generators: a generator function call packages its arguments (and
   closure captures) into a suspended Iterator value without running
   the body. Each pull swaps the generator's saved stack and sole
   frame into the VM, runs until YIELD, return, or failure, then
   swaps the caller's state back. No fibers or extra C stacks: the
   VM frame stack is heap state, so suspension is a state swap, and
   sanitizer fiber annotations do not apply.

   A hot generator body runs as native code instead: the general
   JIT path compiles it as a state machine whose resume entry
   dispatches on the saved instruction pointer, and YIELD exits
   through the native epilogue with the locals and operand stack
   still owned in the heap buffer. Pulls count toward the JIT
   threshold, so a generator compiled mid-life resumes natively
   from exactly the state the VM suspended, and one whose
   compilation declines (or whose executable memory allocation
   fails) keeps running on the VM with identical semantics.

   State layout (heap array, like every iterator state):
     [0] FREYA_ITER_GENERATOR
     [1] suspended stack as a heap array value, or void while the
         generator is running or done. Storing the stack inside the
         heap graph makes suspended locals ordinary GC edges: cycles
         through generator locals are collected after the generator
         is dropped, and dropping a suspended generator releases its
         locals deterministically through the array.
     [2] suspended stack count
     [3] compiled function index
     [4] instruction pointer to resume at
     [5] state: 0 suspended, 1 running, 2 done
     [6] deferred cleanup records, or void
     [7] compiled program pointer, for finalizer routing
     [8] state tag (see freya/gc.h)

   Dropping a suspended generator with deferred cleanups
   enqueues a finalizer (freya/gc.h) instead of releasing the
   stack and cleanups silently; the VM drains it at the next
   safe point, so cleanup runs exactly once, in reverse local
   declaration order, whether the drop is deterministic or
   through cycle collection.

   At a yield the generator frame is the only frame: yield is a
   statement in the generator body, so every call it made has
   returned. Calls, closures, and adapters inside the body run as
   ordinary frames above it between yields. Nested generators swap
   state recursively; the shared call-depth limit bounds nesting,
   and pulling a running generator is a runtime error. */

enum {
    GEN_STACK = FREYA_GEN_SLOT_STACK,
    GEN_STACK_COUNT = FREYA_GEN_SLOT_STACK_COUNT,
    GEN_FUNCTION = FREYA_GEN_SLOT_FUNCTION,
    GEN_IP = FREYA_GEN_SLOT_IP,
    GEN_STATE = FREYA_GEN_SLOT_STATE,
    GEN_DEFERS = FREYA_GEN_SLOT_DEFERS,
    GEN_PROGRAM = FREYA_GEN_SLOT_PROGRAM,
    GEN_TAG = FREYA_GEN_SLOT_TAG,
    GEN_SLOTS = FREYA_GEN_SLOTS
};

_Static_assert(FREYA_ITER_GENERATOR ==
                   FREYA_GENERATOR_ITERATOR_KIND,
               "generator kind must match the runtime tag");

enum { GEN_SUSPENDED = 0, GEN_RUNNING = 1, GEN_DONE = 2 };

void freya_vm_make_generator(FreyaVm *vm, size_t index, size_t argc,
                             FreyaValue *closure_env) {
    const FreyaCompiledFunction *function = &vm->program->functions[index];
    FreyaValue state = freya_value_heap(FREYA_TYPE_ITERATOR, GEN_SLOTS);
    FreyaValue stack = freya_value_array(function->max_locals);
    size_t i;
    memcpy(stack.array->items, vm->stack + vm->stack_count - argc,
           argc * sizeof *stack.array->items);
    vm->stack_count -= argc;
    if (closure_env != NULL) {
        for (i = 0; i < function->capture_count; i++) {
            stack.array->items[argc + i] = freya_value_retain(
                closure_env->array->items[i + 1]);
        }
    }
    state.array->items[0] = freya_value_integer(FREYA_ITER_GENERATOR);
    state.array->items[GEN_STACK] = stack;
    state.array->items[GEN_STACK_COUNT] =
        freya_value_integer((int64_t)function->max_locals);
    state.array->items[GEN_FUNCTION] = freya_value_integer((int64_t)index);
    state.array->items[GEN_IP] = freya_value_integer(0);
    state.array->items[GEN_STATE] = freya_value_integer(GEN_SUSPENDED);
    state.array->items[GEN_PROGRAM] =
        freya_value_integer((int64_t)(uintptr_t)vm->program);
    state.array->items[GEN_TAG] =
        freya_value_integer(FREYA_GENERATOR_STATE_TAG);
    freya_vm_push(vm, state);
}

FREYA_CALLS_GENERATED_CODE
int freya_vm_generator_next(FreyaVm *vm, FreyaValue iterator,
                            FreyaSpan span, FreyaValue *out) {
    FreyaArray *state = iterator.array;
    FreyaValue *saved_stack;
    size_t saved_count;
    size_t saved_capacity;
    FreyaVmFrame *saved_frames;
    size_t saved_frames_capacity;
    size_t saved_frame_count;
    size_t saved_depth;
    FreyaValue saved_result;
    int saved_suspended;
    FreyaVmDefer *saved_defers;
    size_t saved_defer_count;
    size_t saved_defer_capacity;
    FreyaValue stack_array;
    size_t function_index;
    FreyaJitFrame jit_frame;
    size_t count;
    size_t capacity;
    FreyaValue *buffer;
    size_t i;
    int produced = 0;

    if (vm->failed) {
        return 0;
    }
    if (state->items[GEN_STATE].integer_value == GEN_DONE) {
        return 0;
    }
    if (state->items[GEN_STATE].integer_value == GEN_RUNNING) {
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
            "generator is already running; a generator cannot pull "
            "elements from itself");
        return 0;
    }
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH) {
        freya_vm_runtime_error(
            vm, span,
                FREYA_DIAG_RUNTIME_RECURSION,
                "recursion limit exceeded (256 nested calls)");
        return 0;
    }
    /* Hold the state across the pull: the body may drop the
       last external reference to its own iterator, and the
       suspended state must survive until it is stored back.
       Releasing this reference after the pull is what enqueues
       the drop finalizer in that case. */
    freya_value_retain(iterator);

    /* Save the caller's execution state. */
    saved_stack = vm->stack;
    saved_count = vm->stack_count;
    saved_capacity = vm->stack_capacity;
    saved_frame_count = vm->frame_count;
    saved_frames = vm->gen_scratch_frames;
    {
        size_t scratch_capacity =
            vm->gen_scratch_frames_capacity;
        vm->gen_scratch_frames = NULL;
        vm->gen_scratch_frames_capacity = 0;
        if (saved_frame_count > scratch_capacity) {
            saved_frames = (FreyaVmFrame *)freya_vm_xrealloc(
                saved_frames,
                saved_frame_count * sizeof *saved_frames);
            scratch_capacity = saved_frame_count;
        }
        saved_frames_capacity = scratch_capacity;
    }
    memcpy(saved_frames, vm->frames,
           saved_frame_count * sizeof *saved_frames);
    saved_depth = vm->call_depth;
    saved_result = vm->result;
    saved_suspended = vm->suspended;
    saved_defers = vm->defers;
    saved_defer_count = vm->defer_count;
    saved_defer_capacity = vm->defer_capacity;
    vm->defers = NULL;
    vm->defer_count = 0;
    vm->defer_capacity = 0;
    {
        FreyaValue gen_defers = state->items[GEN_DEFERS];
        FreyaVmDefer *scratch = vm->gen_scratch_defers;
        size_t scratch_capacity =
            vm->gen_scratch_defers_capacity;
        state->items[GEN_DEFERS] = freya_value_void();
        vm->gen_scratch_defers = NULL;
        vm->gen_scratch_defers_capacity = 0;
        freya_vm_defers_unpack_into(vm, gen_defers, scratch,
                                    scratch_capacity);
    }

    /* Move the suspended stack into a VM-owned buffer. The heap
       array shell is released with its items cleared, so ownership
       of every value transfers exactly once. */
    stack_array = state->items[GEN_STACK];
    count = (size_t)state->items[GEN_STACK_COUNT].integer_value;
    capacity = count < 256 ? 256 : count;
    buffer = freya_vm_frame_buffer_acquire(vm, capacity,
                                           &capacity);
    memcpy(buffer, stack_array.array->items,
           count * sizeof *buffer);
    /* Void the heap slots (all zero bytes) so the shell,
       kept to hold the stack again at the next suspend,
       does not release the transferred values a second
       time. Its length resets then; until then the void
       slots are exactly what a release would walk. */
    memset(stack_array.array->items, 0, count * sizeof *buffer);
    state->items[GEN_STACK] = freya_value_void();
    state->items[GEN_STATE] = freya_value_integer(GEN_RUNNING);

    vm->stack = buffer;
    vm->stack_count = count;
    vm->stack_capacity = capacity;
    vm->frames[0].function =
        &vm->program
             ->functions[(size_t)state->items[GEN_FUNCTION].integer_value];
    vm->frames[0].ip = (size_t)state->items[GEN_IP].integer_value;
    vm->frames[0].base = 0;
    vm->frames[0].writeback_slot = (size_t)-1;
    vm->frames[0].writeback_value = NULL;
    vm->frame_count = 1;
    vm->call_depth = saved_depth + 1;
    vm->suspended = 0;
    vm->yield_value = freya_value_void();

    function_index = (size_t)state->items[GEN_FUNCTION].integer_value;
    vm->call_counts[function_index]++;
    freya_vm_maybe_compile(vm, function_index);
    if (vm->options.jit != NULL &&
        vm->jit_codes[function_index] != NULL &&
        vm->options.jit->code_kind(vm->jit_codes[function_index]) ==
            FREYA_JIT_GENERAL) {
        /* Native resume: the heap buffer is the frame, the saved
           instruction pointer selects the resume state, and the
           VM frame at base 0 above keeps shared handlers,
           nested frames, and diagnostics identical to the VM
           path. */
        const FreyaCompiledFunction *function =
            &vm->program->functions[function_index];
        size_t need = function->max_locals +
                      vm->options.jit->code_max_stack(
                          vm->jit_codes[function_index]) +
                      64;
        if (capacity < need) {
            /* Native code writes operand slots up to the proven
               depth without growing the buffer first. */
            buffer = (FreyaValue *)freya_vm_xrealloc(
                buffer, need * sizeof *buffer);
            capacity = need;
            vm->stack = buffer;
            vm->stack_capacity = capacity;
        }
        memset(&jit_frame, 0, sizeof jit_frame);
        jit_frame.slots = buffer;
        jit_frame.sp = buffer + count;
        jit_frame.capacity = capacity;
        jit_frame.locals = function->max_locals;
        jit_frame.function_index = function_index;
        jit_frame.result = freya_value_void();
        jit_frame.yield_value = freya_value_void();
        jit_frame.count_ptr = &vm->stack_count;
        jit_frame.resume_offset =
            (size_t)state->items[GEN_IP].integer_value;
        if (vm->stats != NULL) {
            vm->stats->jit_calls++;
        }
        vm->options.jit->code_general_entry(
            vm->jit_codes[function_index])(&vm->jit_ctx, &jit_frame);
        /* The buffer may have moved when a helper grew the stack;
           frame.sp is the exact owned top on every exit. */
        vm->stack = jit_frame.slots;
        vm->stack_capacity = jit_frame.capacity;
        vm->stack_count = (size_t)(jit_frame.sp - jit_frame.slots);
        if (jit_frame.suspended) {
            vm->suspended = 1;
            vm->yield_value = jit_frame.yield_value;
            vm->frames[0].ip = jit_frame.resume_offset;
        } else {
            /* Before deferred cleanups below run. */
            freya_vm_restore_borrowed_dynamic(vm->stack,
                                              vm->stack_count);
            freya_vm_translate_jit_error(vm);
            if (jit_frame.returned) {
                vm->result = jit_frame.result;
            }
        }
    } else {
        freya_vm_execute(vm, 0);
    }

    if (vm->suspended && !vm->failed) {
        /* Suspend again: copy the stack back into the heap
           graph, reusing the shell the stack came from when
           it still fits. */
        FreyaValue suspended_stack;
        if (stack_array.array->capacity >= vm->stack_count) {
            suspended_stack = stack_array;
            suspended_stack.array->length = vm->stack_count;
        } else {
            freya_value_release(stack_array);
            suspended_stack = freya_value_array(vm->stack_count);
        }
        memcpy(suspended_stack.array->items, vm->stack,
               vm->stack_count * sizeof *suspended_stack.array->items);
        state->items[GEN_STACK] = suspended_stack;
        state->items[GEN_STACK_COUNT] =
            freya_value_integer((int64_t)vm->stack_count);
        state->items[GEN_IP] =
            freya_value_integer((int64_t)vm->frames[0].ip);
        state->items[GEN_STATE] = freya_value_integer(GEN_SUSPENDED);
        state->items[GEN_DEFERS] = freya_vm_defers_pack(vm);
        *out = vm->yield_value;
        vm->yield_value = freya_value_void();
        produced = 1;
    } else {
        /* Returned, failed, or exited: release whatever the frame
           still holds (on failure the stack holds locals and
           temporaries; on return it is empty and the void result
           is released). The generator is done either way, so a
           later pull is None, never a resume of dead state. */
        freya_vm_defer_run_all(vm);
        /* Reverse order: temporaries, then locals newest
           first, as an ordinary block exit releases. */
        i = vm->stack_count;
        while (i > 0) {
            i--;
            freya_value_release(vm->stack[i]);
        }
        if (vm->suspended) {
            freya_value_release(vm->yield_value);
            vm->yield_value = freya_value_void();
            vm->suspended = 0;
        }
        if (!vm->failed) {
            freya_value_release(vm->result);
        }
        state->items[GEN_STACK] = freya_value_void();
        state->items[GEN_STACK_COUNT] = freya_value_integer(0);
        state->items[GEN_STATE] = freya_value_integer(GEN_DONE);
        freya_value_release(stack_array);
    }

    freya_vm_frame_buffer_release(vm, vm->stack,
                                  vm->stack_capacity);
    vm->stack = saved_stack;
    vm->stack_count = saved_count;
    vm->stack_capacity = saved_capacity;
    memcpy(vm->frames, saved_frames,
           saved_frame_count * sizeof *saved_frames);
    if (vm->gen_scratch_frames == NULL) {
        vm->gen_scratch_frames = saved_frames;
        vm->gen_scratch_frames_capacity = saved_frames_capacity;
    } else {
        /* A nested pull returned its buffer first; keep one. */
        free(saved_frames);
    }
    vm->frame_count = saved_frame_count;
    vm->call_depth = saved_depth;
    vm->result = saved_result;
    vm->suspended = saved_suspended;
    if (vm->gen_scratch_defers == NULL) {
        vm->gen_scratch_defers = vm->defers;
        vm->gen_scratch_defers_capacity = vm->defer_capacity;
    } else {
        free(vm->defers);
    }
    vm->defers = saved_defers;
    vm->defer_count = saved_defer_count;
    vm->defer_capacity = saved_defer_capacity;
    freya_value_release(iterator);
    freya_vm_drain_finalizers(vm);
    if (produced && vm->failed) {
        freya_value_release(*out);
        *out = freya_value_void();
        produced = 0;
    }
    return produced;
}
