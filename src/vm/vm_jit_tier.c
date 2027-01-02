#include "vm/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "core/utf8.h"
#include "freya/gc.h"
#include "freya/value.h"

/* Generated code carries no UBSan function-type metadata; see
   vm.c. Functions that call into generated code opt out of
   that one check. */
#if defined(__clang__)
#define FREYA_CALLS_GENERATED_CODE __attribute__((no_sanitize("function")))
#else
#define FREYA_CALLS_GENERATED_CODE
#endif

/* JIT tiering: compile thresholds, eager main compilation,
   general-code invocation, and on-stack replacement transfer. */

/* A borrowed dynamic splice leaves the concrete slot of
   the kept dynamic value void while its body runs, with
   the borrow tag naming the inline self slot (see
   src/jit/inline.c). The splice exit moves self back; an
   error exit reaches the frame cleanup instead, which
   calls this before releasing the slots or running
   deferred cleanups, so aliases observe the unmutated
   concrete value exactly as on the shared path, where
   the retained self copy is discarded on an error. The
   proof bars a failing instruction after the first self
   mutation, so the value moved back here is always the
   one that moved out. */
void freya_vm_restore_borrowed_dynamic(FreyaValue *slots,
                                       size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        FreyaValue *dynamic = &slots[i];
        size_t self_slot;
        if (dynamic->kind != FREYA_TYPE_DYNAMIC ||
            (dynamic->value_aux & 0xFFFF0000u) !=
                FREYA_JIT_DYNAMIC_BORROW_TAG) {
            continue;
        }
        self_slot =
            dynamic->value_aux & ~FREYA_JIT_DYNAMIC_BORROW_TAG;
        dynamic->value_aux = FREYA_VALUE_SHARED;
        if (self_slot < count &&
            dynamic->array->items[0].kind == FREYA_TYPE_VOID) {
            dynamic->array->items[0] = slots[self_slot];
            slots[self_slot] = freya_value_void();
        }
    }
}
void freya_vm_unwind(FreyaVm *vm) {
    /* Deferred cleanups run on every unwind path (runtime
       error, panic, exit) before locals are released. */
    freya_vm_defer_run_all(vm);
    while (vm->stack_count > 0) {
        freya_value_release(freya_vm_pop(vm));
    }
    vm->frame_count = 0;
}


/* Kind of a compiled function, FREYA_JIT_NONE when no JIT
   interface was supplied or compilation declined. */
FreyaJitKind freya_vm_jit_code_kind(const FreyaVm *vm,
                                  const FreyaJitCode *code) {
    if (vm->options.jit == NULL || code == NULL) {
        return FREYA_JIT_NONE;
    }
    return vm->options.jit->code_kind(code);
}

/* Compiles one function to native code, recording the outcome so
   a declined function is never retried. The caller has checked
   that the JIT is enabled and an interface was supplied. With
   osr set, compilation goes through compile_osr so the code may
   be entered at a loop head with a live frame; general code may
   always be entered that way (its resume dispatch is part of
   every general compilation), while ordinary scalar code may
   not, because it may carry the inlining transform. */
static void jit_compile_osr(FreyaVm *vm, size_t index, int osr) {
    if (vm->jit_state[index] != 0) {
        return;
    }
    vm->jit_codes[index] =
        osr && vm->options.jit->compile_osr != NULL
            ? vm->options.jit->compile_osr(vm->program, index)
            : vm->options.jit->compile(vm->program, index);
    vm->jit_state[index] = vm->jit_codes[index] != NULL ? 1 : 2;
    if (vm->jit_codes[index] != NULL) {
        FreyaVmJitCache *cache = &vm->jit_cache[index];
        cache->kind = (uint8_t)vm->options.jit->code_kind(
            vm->jit_codes[index]);
        if (cache->kind == FREYA_JIT_GENERAL) {
            size_t locals = vm->program->functions[index].max_locals;
            if (vm->options.jit->code_locals != NULL) {
                size_t code_locals = vm->options.jit->code_locals(
                    vm->jit_codes[index]);
                if (code_locals > locals) {
                    locals = code_locals;
                }
            }
            cache->entry = vm->options.jit->code_general_entry(
                vm->jit_codes[index]);
            cache->locals = locals;
            cache->capacity =
                locals +
                vm->options.jit->code_max_stack(vm->jit_codes[index]) +
                64;
        }
    }
    vm->jit_osr_ready[index] =
        vm->jit_codes[index] != NULL &&
        (osr || vm->jit_cache[index].kind == FREYA_JIT_GENERAL);
    if (vm->jit_cache[index].kind == FREYA_JIT_SCALAR) {
        FreyaJitEntry entry = vm->options.jit->code_entry(vm->jit_codes[index]);
        memcpy(&vm->jit_scalar_entries[index], &entry, sizeof entry);
    }
    if (vm->jit_codes[index] != NULL && vm->stats != NULL) {
        vm->stats->jit_compiled++;
    }
}

static void jit_compile(FreyaVm *vm, size_t index) {
    jit_compile_osr(vm, index, 0);
}

void freya_vm_maybe_compile(FreyaVm *vm, size_t index) {
    if (!vm->options.jit_enabled || vm->options.jit == NULL ||
        vm->call_counts[index] < vm->options.jit_threshold) {
        return;
    }
    jit_compile(vm, index);
}

/* Whether the chunk contains a backward jump: a loop back edge.
   The scan decodes with the shared instruction-length table, so
   operand bytes are never mistaken for opcodes. Jump offsets are
   relative to the next instruction; a negative offset targets an
   earlier instruction. */
static int chunk_has_backward_jump(const FreyaChunk *chunk) {
    size_t offset = 0;
    while (offset < chunk->count) {
        size_t length = freya_bytecode_instruction_length(chunk, offset);
        FreyaOpcode opcode;
        if (length == 0) {
            return 0;
        }
        opcode = (FreyaOpcode)chunk->code[offset];
        if (freya_opcode_is_jump(opcode) &&
            freya_bytecode_read_i32(chunk, offset + 1) < 0) {
            return 1;
        }
        offset += length;
    }
    return 0;
}

/* Eager compilation for main: main is entered once, so its call
   count never reaches the hotness threshold and a hot loop in
   main would run on the VM for the whole program. A backward
   jump is the static evidence that main may loop, so compile it
   on entry regardless of the threshold. A main with no loop
   stays on the VM and cold programs pay no JIT cost. --no-jit
   (jit_enabled clear, or no interface) and a debugger hook keep
   main on the VM exactly as before. */
void freya_vm_jit_compile_main_eagerly(FreyaVm *vm, size_t index) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    if (!vm->options.jit_enabled || vm->options.jit == NULL ||
        vm->options.debug_hook != NULL || function->is_generator ||
        !chunk_has_backward_jump(&function->chunk)) {
        return;
    }
    jit_compile(vm, index);
}

static FreyaDiagCode jit_error_diag_code(int code) {
    switch (code) {
    case FREYA_JIT_ERROR_OVERFLOW:
    case FREYA_JIT_ERROR_DIVISION_BY_ZERO:
    case FREYA_JIT_ERROR_MODULO_BY_ZERO:
    case FREYA_JIT_ERROR_SHIFT:
    case FREYA_JIT_ERROR_SQRT_NEGATIVE:
        return FREYA_DIAG_RUNTIME_ARITHMETIC;
    case FREYA_JIT_ERROR_RECURSION_LIMIT:
        return FREYA_DIAG_RUNTIME_RECURSION;
    case FREYA_JIT_ERROR_ASSERTION:
        return FREYA_DIAG_RUNTIME_ASSERTION;
    default:
        return FREYA_DIAG_RUNTIME_FAILURE;
    }
}

static const char *jit_error_message(int code) {
    switch (code) {
    case FREYA_JIT_ERROR_OVERFLOW:
        return "integer overflow";
    case FREYA_JIT_ERROR_DIVISION_BY_ZERO:
        return "division by zero";
    case FREYA_JIT_ERROR_MODULO_BY_ZERO:
        return "modulo by zero";
    case FREYA_JIT_ERROR_SHIFT:
        return "shift count out of range";
    case FREYA_JIT_ERROR_SQRT_NEGATIVE:
        return "sqrt of a negative float";
    case FREYA_JIT_ERROR_ASSERTION:
        return "assertion failed";
    case FREYA_JIT_ERROR_RECURSION_LIMIT:
        return "recursion limit exceeded (256 nested calls)";
    default:
        return "runtime error";
    }
}

/* Consumes the recorded JIT error: it becomes the VM
   diagnostic exactly once, and the context field clears
   whether or not a diagnostic was added. Deferred
   cleanups and finalizers run with the VM failure
   cleared under the original outcome, and a cleanup that
   enters native code - a dynamic get in a DEFER, say -
   must not re-translate the stale error on its return
   and fail before its own result is observed. A
   VM_FAILED record needs no diagnostic (the helper
   already set the VM failure) and clears the same way,
   so scalar native code checking the field after a call
   sees only an error that call recorded. */
void freya_vm_translate_jit_error(FreyaVm *vm) {
    int code = vm->jit_ctx.error_code;
    if (code == FREYA_JIT_OK) {
        return;
    }
    vm->jit_ctx.error_code = FREYA_JIT_OK;
    if (code != FREYA_JIT_ERROR_VM_FAILED && !vm->failed) {
        const FreyaCompiledFunction *function =
            &vm->program->functions[vm->jit_ctx.error_function];
        freya_vm_runtime_error_at(
            vm, function,
            function->chunk.spans[vm->jit_ctx.error_offset],
            jit_error_diag_code(code), jit_error_message(code));
    }
}

/* Enters native code. Caller has checked the depth limit; this
   accounts the native frame and translates a recorded JIT error
   into a diagnostic exactly once. */
FREYA_CALLS_GENERATED_CODE
int64_t freya_vm_invoke_native(FreyaVm *vm, size_t index, const int64_t *args) {
    FreyaJitEntry entry = vm->options.jit->code_entry(vm->jit_codes[index]);
    int64_t result;
    vm->call_depth++;
    if (vm->stats != NULL) {
        vm->stats->jit_calls++;
    }
    result = entry(&vm->jit_ctx, args);
    vm->call_depth--;
    freya_vm_translate_jit_error(vm);
    return result;
}

/* Enters general-path native code. The owned arguments are on top
   of the current stack; they move into a fresh heap frame buffer
   (locals, then operand stack) that becomes the VM value stack for
   the duration, with a VM frame at base 0 so shared handlers,
   nested frames, writeback, and diagnostics see the same state as
   a VM frame. The caller's buffer is inactive and cannot move
   while native code runs, so a writeback pointer into it stays
   valid. On failure every slot below the frame top is still an
   owned value exactly once (helpers restore that invariant), so
   releasing the buffer contents is the exact cleanup. */
/* Recycled general-path frame buffers. General calls are
   frequent and the buffer contents are fully reinitialized by
   the caller (locals written or copied in, operand slots written
   before they are read), so a pooled buffer needs no clearing.
   Nested general frames hold distinct buffers; the pool only
   holds buffers of returned frames, at most eight, so retained
   memory is bounded by eight frame buffers. */
FreyaValue *freya_vm_frame_buffer_acquire(FreyaVm *vm, size_t capacity,
                                            size_t *capacity_out) {
    size_t i;
    /* The most recently returned buffer is the likeliest fit
       and the warmest in cache: a hot call loop reacquires
       the same buffer every iteration. */
    if (vm->jit_frame_pool_count > 0 &&
        vm->jit_frame_pool_capacity[vm->jit_frame_pool_count - 1] >=
            capacity) {
        vm->jit_frame_pool_count--;
        *capacity_out =
            vm->jit_frame_pool_capacity[vm->jit_frame_pool_count];
        return vm->jit_frame_pool[vm->jit_frame_pool_count];
    }
    for (i = 0; i < vm->jit_frame_pool_count; i++) {
        if (vm->jit_frame_pool_capacity[i] >= capacity) {
            FreyaValue *slots = vm->jit_frame_pool[i];
            *capacity_out = vm->jit_frame_pool_capacity[i];
            vm->jit_frame_pool_count--;
            vm->jit_frame_pool[i] =
                vm->jit_frame_pool[vm->jit_frame_pool_count];
            vm->jit_frame_pool_capacity[i] =
                vm->jit_frame_pool_capacity[vm->jit_frame_pool_count];
            return slots;
        }
    }
    *capacity_out = capacity;
    return (FreyaValue *)freya_vm_xrealloc(
        NULL, capacity * sizeof(FreyaValue));
}

void freya_vm_frame_buffer_release(FreyaVm *vm, FreyaValue *slots,
                                     size_t capacity) {
    if (vm->jit_frame_pool_count < 8) {
        vm->jit_frame_pool[vm->jit_frame_pool_count] = slots;
        vm->jit_frame_pool_capacity[vm->jit_frame_pool_count] =
            capacity;
        vm->jit_frame_pool_count++;
    } else {
        free(slots);
    }
}

/* Local slots the compiled general frame expects below its
   operand stack: the function's own, plus the inline area when
   small callees were inlined into it. An embedder table without
   code_locals never inlines, so max_locals is exact there. */
static size_t jit_code_locals(FreyaVm *vm, size_t index) {
    if (vm->jit_cache[index].capacity != 0) {
        return vm->jit_cache[index].locals;
    }
    return vm->program->functions[index].max_locals;
}

FREYA_CALLS_GENERATED_CODE
FreyaValue freya_vm_invoke_general(FreyaVm *vm, size_t index, size_t argc,
                                 FreyaValue *closure_env,
                                 size_t writeback_slot,
                                 FreyaValue *writeback_value) {
    const FreyaCompiledFunction *callee = &vm->program->functions[index];
    FreyaJitFrame frame;
    FreyaValue *saved_stack = vm->stack;
    size_t saved_count = vm->stack_count;
    size_t saved_capacity = vm->stack_capacity;
    size_t saved_frames = vm->frame_count;
    size_t saved_depth = vm->call_depth;
    size_t defer_floor = vm->defer_count;
    const FreyaVmJitCache *cache = &vm->jit_cache[index];
    size_t locals = cache->capacity != 0
                        ? cache->locals
                        : jit_code_locals(vm, index);
    size_t capacity = cache->capacity != 0
                          ? cache->capacity
                          : locals + vm->options.jit->code_max_stack(
                                         vm->jit_codes[index]) +
                                64;
    size_t filled = argc;
    size_t i;
    FreyaValue result = freya_value_void();
    if (vm->frame_count >= FREYA_MAX_FRAMES) {
        /* The frame array bound (cleanup nesting past the
           call depth): the arguments release exactly as a
           failed frame's owned slots do, and the caller
           observes the recursion-limit failure. */
        FreyaSpan span = freya_span_make(0, 0, 0, 0);
        size_t arg;
        if (vm->frame_count > 0) {
            const FreyaVmFrame *caller =
                &vm->frames[vm->frame_count - 1];
            if (caller->ip > 0 &&
                caller->ip <= caller->function->chunk.count) {
                span = caller->function->chunk
                           .spans[caller->ip - 1];
            }
        }
        for (arg = 0; arg < argc; arg++) {
            freya_value_release(
                vm->stack[vm->stack_count - argc + arg]);
        }
        vm->stack_count -= argc;
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_RECURSION,
            "recursion limit exceeded (256 nested calls)");
        return freya_value_void();
    }
    frame.slots = freya_vm_frame_buffer_acquire(vm, capacity, &capacity);
    frame.capacity = capacity;
    frame.locals = locals;
    frame.function_index = index;
    frame.writeback_value = NULL;
    frame.result = freya_value_void();
    frame.returned = 0;
    frame.count_ptr = &vm->stack_count;
    frame.resume_offset = 0;
    frame.suspended = 0;
    frame.yield_value = freya_value_void();
    frame.helper_function = 0;
    if (argc > 0) {
        memcpy(frame.slots, vm->stack + vm->stack_count - argc,
               argc * sizeof *frame.slots);
    }
    vm->stack_count -= argc;
    if (closure_env != NULL) {
        for (i = 0; i < callee->capture_count; i++) {
            frame.slots[argc + i] = freya_value_retain(
                closure_env->array->items[i + 1]);
        }
        filled += callee->capture_count;
    }
    /* A void value is all zero bytes (kind 0). Only the
       locals neither argument nor capture filled start
       void; the rest were just written above. */
    if (filled < locals) {
        memset(frame.slots + filled, 0,
               (locals - filled) * sizeof *frame.slots);
    }
    if (writeback_value != NULL) {
        frame.writeback_value = writeback_value;
    } else if (writeback_slot != (size_t)-1 && saved_frames > 0) {
        frame.writeback_value =
            &saved_stack[vm->frames[saved_frames - 1].base +
                         writeback_slot];
    }
    frame.sp = frame.slots + locals;
    vm->stack = frame.slots;
    vm->stack_count = locals;
    vm->stack_capacity = capacity;
    vm->frames[vm->frame_count].function = callee;
    vm->frames[vm->frame_count].ip = 0;
    vm->frames[vm->frame_count].base = 0;
    vm->frames[vm->frame_count].writeback_slot = (size_t)-1;
    vm->frames[vm->frame_count].writeback_value = NULL;
    vm->frame_count++;
    vm->call_depth++;
    if (vm->stats != NULL) {
        vm->stats->jit_calls++;
    }
    if (cache->entry != NULL) {
        cache->entry(&vm->jit_ctx, &frame);
    } else {
        vm->options.jit->code_general_entry(
            vm->jit_codes[index])(&vm->jit_ctx, &frame);
    }
    if (frame.returned && !vm->failed) {
        result = frame.result;
    } else {
        size_t owned = (size_t)(frame.sp - frame.slots);
        FreyaSpan span = freya_span_make(0, 0, 0, 0);
        freya_vm_restore_borrowed_dynamic(frame.slots, owned);
        /* A recorded native error becomes the diagnostic
           before the cleanups run, so they run suppressed
           under it and a cleanup entering native code does
           not re-translate it; the span the cleanups are
           called at is the error site, as the VM unwind
           names the failing instruction. A helper failure
           already recorded its diagnostic and names no
           span here; its cleanups run suppressed either
           way. The deferred cleanups this frame and its
           spliced segments registered run against the
           frame buffer before it is released, in
           destruction order, and the remaining owned slots
           release after them. */
        if (vm->jit_ctx.error_code != FREYA_JIT_OK &&
            vm->jit_ctx.error_code != FREYA_JIT_ERROR_VM_FAILED) {
            const FreyaCompiledFunction *error_function =
                &vm->program
                     ->functions[vm->jit_ctx.error_function];
            span = error_function->chunk
                       .spans[vm->jit_ctx.error_offset];
        }
        freya_vm_translate_jit_error(vm);
        vm->stack = frame.slots;
        vm->stack_capacity = frame.capacity;
        freya_vm_defer_unwind_frame(vm, defer_floor, owned,
                                    span);
        /* A cleanup may have grown the stack buffer; the
           buffer to pool is the one the VM stack names
           now, at the indices the records named. */
        frame.slots = vm->stack;
        frame.capacity = vm->stack_capacity;
        if (frame.returned) {
            freya_value_release(frame.result);
        }
    }
    freya_vm_frame_buffer_release(vm, frame.slots, frame.capacity);
    vm->stack = saved_stack;
    vm->stack_count = saved_count - argc;
    vm->stack_capacity = saved_capacity;
    vm->frame_count = saved_frames;
    vm->call_depth = saved_depth;
    if (vm->jit_ctx.error_code != FREYA_JIT_OK) {
        freya_vm_translate_jit_error(vm);
    }
    return result;
}

/* On-stack replacement: a frame running on the VM whose loop
   back edge has been taken the threshold number of times tiers
   up mid-execution. The live frame - locals and operand stack
   at the loop head - transfers into native code, which then
   runs the function to its return (or failure) exactly as if
   the call had entered native code at the loop head. There is
   no deoptimization back to the VM.

   Ownership invariants, per path:
   - General: the copied slots are the same owned references the
     VM frame held, moved into a heap frame buffer that becomes
     the VM stack for the duration, with the VM frame rebased to
     0. Caller frames below stay in the saved stack buffer,
     inactive and immovable while native code runs, so a
     writeback pointer into a caller local stays valid. The
     saved stack count truncates to the frame base before entry,
     so the stale copies above it are never released twice: on
     return the buffer contents are released by the return
     helper, on failure every slot below the frame top is still
     owned exactly once and is released here.
   - Scalar: locals and operand slots are scalars (eligibility
     proved no heap references, captures, or cells), so the
     transfer copies bit patterns into the argument array and
     the context osr_offset selector picks the loop head. The VM
     slots are released after native code returns; for scalars
     that is a no-op, and it keeps the ownership accounting
     exact if a slot ever held more.
   Either way the frame is popped and its result pushed (or
   recorded as the run result for the outermost frame), exactly
   as the RETURN opcode does, and a recorded JIT error becomes
   the same diagnostic the VM path would have produced. */

/* Pops the transferred frame and delivers its result. The
   caller has restored vm->stack to the saved buffer and
   frame_count/call_depth to the values including this frame. */
static void osr_finish_frame(FreyaVm *vm, size_t base, FreyaValue result) {
    vm->stack_count = base;
    vm->frame_count--;
    vm->call_depth--;
    if (vm->frame_count == 0) {
        vm->result = result;
    } else {
        freya_vm_push(vm, result);
    }
}

FREYA_CALLS_GENERATED_CODE
static void osr_transfer_general(FreyaVm *vm, size_t index, size_t target) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    FreyaVmFrame *frame = &vm->frames[vm->frame_count - 1];
    size_t base = frame->base;
    size_t copied = vm->stack_count - base;
    size_t locals = jit_code_locals(vm, index);
    size_t depth = copied - function->max_locals;
    size_t capacity = vm->jit_cache[index].capacity != 0
                          ? vm->jit_cache[index].capacity
                          : locals + vm->options.jit->code_max_stack(
                                         vm->jit_codes[index]) +
                                64;
    FreyaValue *saved_stack = vm->stack;
    size_t saved_capacity = vm->stack_capacity;
    size_t saved_frames = vm->frame_count;
    size_t saved_depth = vm->call_depth;
    FreyaValue *writeback_value = frame->writeback_value;
    FreyaJitFrame jit_frame;
    FreyaValue result = freya_value_void();
    size_t defer_floor = vm->defer_count;
    size_t i;
    if (capacity < locals + depth + 64) {
        capacity = locals + depth + 64;
    }
    if (writeback_value == NULL &&
        frame->writeback_slot != (size_t)-1 && saved_frames > 1) {
        writeback_value =
            &saved_stack[vm->frames[saved_frames - 2].base +
                         frame->writeback_slot];
    }
    memset(&jit_frame, 0, sizeof jit_frame);
    jit_frame.slots = freya_vm_frame_buffer_acquire(vm, capacity, &capacity);
    jit_frame.capacity = capacity;
    jit_frame.locals = locals;
    jit_frame.function_index = index;
    jit_frame.writeback_value = writeback_value;
    jit_frame.result = freya_value_void();
    jit_frame.yield_value = freya_value_void();
    jit_frame.count_ptr = &vm->stack_count;
    jit_frame.resume_offset = target;
    /* The function's own locals copy slot for slot, the inline
       locals area (when small callees were inlined) starts void,
       and the operand stack sits above both. */
    memcpy(jit_frame.slots, saved_stack + base,
           function->max_locals * sizeof *jit_frame.slots);
    memset(jit_frame.slots + function->max_locals, 0,
           (locals - function->max_locals) *
               sizeof *jit_frame.slots);
    memcpy(jit_frame.slots + locals,
           saved_stack + base + function->max_locals,
           depth * sizeof *jit_frame.slots);
    jit_frame.sp = jit_frame.slots + locals + depth;
    /* Deferred cleanups this frame registered on the VM
       name its locals in the saved buffer; rebase them
       into the transferred frame, slot for slot, with the
       operand base at the transferred locals end. Records
       of caller frames keep naming the saved buffer and
       run on the outer unwind, after this frame. */
    {
        size_t record = vm->defer_count;
        while (record > 0 &&
               vm->defers[record - 1].owner >= saved_frames) {
            record--;
        }
        defer_floor = record;
        for (i = defer_floor; i < vm->defer_count; i++) {
            FreyaVmDefer *defer = &vm->defers[i];
            if (defer->watermark != (size_t)-1 &&
                defer->watermark >= base) {
                defer->watermark -= base;
            }
            if (defer->locals_end != (size_t)-1 &&
                defer->locals_end >= base) {
                defer->locals_end -= base;
            }
            if (defer->operand_base != (size_t)-1) {
                defer->operand_base = locals;
            }
        }
    }
    vm->stack = jit_frame.slots;
    vm->stack_count = locals + depth;
    vm->stack_capacity = capacity;
    frame->base = 0;
    frame->ip = target;
    frame->writeback_slot = (size_t)-1;
    frame->writeback_value = NULL;
    if (vm->stats != NULL) {
        vm->stats->jit_calls++;
    }
    if (vm->jit_cache[index].entry != NULL) {
        vm->jit_cache[index].entry(&vm->jit_ctx, &jit_frame);
    } else {
        vm->options.jit->code_general_entry(vm->jit_codes[index])(
            &vm->jit_ctx, &jit_frame);
    }
    if (jit_frame.returned && !vm->failed) {
        result = jit_frame.result;
    } else {
        size_t owned = (size_t)(jit_frame.sp - jit_frame.slots);
        FreyaSpan span = freya_span_make(0, 0, 0, 0);
        freya_vm_restore_borrowed_dynamic(jit_frame.slots,
                                          owned);
        if (vm->jit_ctx.error_code != FREYA_JIT_OK &&
            vm->jit_ctx.error_code != FREYA_JIT_ERROR_VM_FAILED) {
            const FreyaCompiledFunction *error_function =
                &vm->program
                     ->functions[vm->jit_ctx.error_function];
            span = error_function->chunk
                       .spans[vm->jit_ctx.error_offset];
        }
        freya_vm_translate_jit_error(vm);
        vm->stack = jit_frame.slots;
        vm->stack_capacity = jit_frame.capacity;
        freya_vm_defer_unwind_frame(vm, defer_floor, owned,
                                    span);
        jit_frame.slots = vm->stack;
        jit_frame.capacity = vm->stack_capacity;
        if (jit_frame.returned) {
            freya_value_release(jit_frame.result);
        }
        if (jit_frame.suspended) {
            /* Unreachable: only generator bodies yield, and they
               never transfer. Release to keep ownership exact. */
            freya_value_release(jit_frame.yield_value);
        }
    }
    freya_vm_frame_buffer_release(vm, jit_frame.slots, jit_frame.capacity);
    vm->stack = saved_stack;
    vm->stack_capacity = saved_capacity;
    vm->frame_count = saved_frames;
    vm->call_depth = saved_depth;
    freya_vm_translate_jit_error(vm);
    osr_finish_frame(vm, base, result);
}

FREYA_CALLS_GENERATED_CODE
static void osr_transfer_scalar(FreyaVm *vm, size_t index, size_t target) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    FreyaVmFrame *frame = &vm->frames[vm->frame_count - 1];
    size_t base = frame->base;
    size_t copied = vm->stack_count - base;
    int64_t small[64];
    int64_t *args = copied <= 64
                        ? small
                        : (int64_t *)freya_vm_xrealloc(
                              NULL, copied * sizeof *args);
    FreyaJitEntry entry =
        vm->options.jit->code_entry(vm->jit_codes[index]);
    int64_t bits;
    FreyaValue result;
    size_t i;
    for (i = 0; i < copied; i++) {
        args[i] = vm->options.jit->value_bits(vm->stack[base + i]);
    }
    /* The selector is read and cleared by the generated
       prologue before any call, so nested scalar calls observe
       an ordinary entry. The frame already counts toward the
       call depth, so entry does not adjust it. */
    vm->jit_ctx.osr_offset = target + 1;
    if (vm->stats != NULL) {
        vm->stats->jit_calls++;
    }
    bits = entry(&vm->jit_ctx, args);
    vm->jit_ctx.osr_offset = 0;
    if (args != small) {
        free(args);
    }
    freya_vm_translate_jit_error(vm);
    i = vm->stack_count;
    while (i > base) {
        FreyaValue old;
        i--;
        old = vm->stack[i];
        vm->stack[i] = freya_value_void();
        freya_value_release(old);
    }
    result = vm->failed
                 ? freya_value_void()
                 : vm->options.jit->bits_value(function->return_kind,
                                               bits);
    osr_finish_frame(vm, base, result);
}

/* Back-edge hook, called from the jump opcodes after a taken
   backward jump has updated the frame ip to the loop head.
   Counts the back edge and, at the threshold, compiles the
   function for OSR and transfers the live frame. Frames that
   cannot transfer finish on the VM: generator bodies (they tier
   up on pulls), the REPL session chunk (its locals are
   extracted on return), scalar frames with captures or a
   writeback target (the scalar entry has nowhere to put them),
   and any frame while a debugger hook is installed (line events
   only fire for VM frames). --no-jit and a missing compile_osr
   keep every frame on the VM exactly as before. */
void freya_vm_osr_back_edge(FreyaVm *vm, int32_t jump) {
    FreyaVmFrame *frame;
    const FreyaCompiledFunction *function;
    size_t index;
    if (jump >= 0 || !vm->options.jit_enabled ||
        vm->options.jit == NULL ||
        vm->options.jit->compile_osr == NULL ||
        vm->options.debug_hook != NULL || vm->frame_count == 0) {
        return;
    }
    frame = &vm->frames[vm->frame_count - 1];
    function = frame->function;
    if (function->is_generator || function->is_async ||
        (vm->session_frame && vm->frame_count == 1)) {
        return;
    }
    index = (size_t)(function - vm->program->functions);
    if (vm->jit_state[index] == 2 ||
        (vm->jit_state[index] == 1 && !vm->jit_osr_ready[index])) {
        return; /* declined, or compiled without OSR entry */
    }
    if (++vm->back_edge_counts[index] < vm->options.jit_threshold) {
        return;
    }
    if (vm->jit_state[index] == 0) {
        jit_compile_osr(vm, index, 1);
    }
    if (vm->jit_codes[index] == NULL || !vm->jit_osr_ready[index]) {
        return;
    }
    if (vm->jit_cache[index].kind == FREYA_JIT_GENERAL) {
        osr_transfer_general(vm, index, frame->ip);
    } else if (function->capture_count == 0 &&
               frame->writeback_slot == (size_t)-1 &&
               frame->writeback_value == NULL) {
        osr_transfer_scalar(vm, index, frame->ip);
    }
}

/* Called from generated code for every Freya call. Hot callees run
   native; unsupported callees run as a VM frame on the shared
   stack, so mixed JIT/VM call graphs keep one depth limit and one
   diagnostic path. */
int64_t freya_jit_call_helper(FreyaJitContext *context,
                              const int64_t *args, int callee_index,
                              int caller_index, int call_offset) {
    FreyaVm *vm = (FreyaVm *)context->vm;
    const FreyaCompiledFunction *callee =
        &vm->program->functions[callee_index];
    size_t saved_frames;
    size_t i;
    FreyaValue value;
    int64_t bits;
    /* Scalar native code has no heap locals, but a queued drop
       finalizer can still change observable state or exit; drain
       at the same call boundary the VM drains between the store
       that queued it and this call. */
    freya_vm_drain_finalizers(vm);
    if (vm->failed || vm->exited) {
        context->error_code = FREYA_JIT_ERROR_VM_FAILED;
        return 0;
    }
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH ||
        vm->frame_count >= FREYA_MAX_FRAMES) {
        context->error_code = FREYA_JIT_ERROR_RECURSION_LIMIT;
        context->error_function = caller_index;
        context->error_offset = call_offset;
        return 0;
    }
    if (callee->is_foreign || callee->is_native) {
        /* No native code exists for a C or host callee: enter
           through the VM, which performs the FFI or host call
           and pushes the scalar result. */
        FreyaValue result;
        FreyaSpan span = vm->program->functions[caller_index]
                             .chunk.spans[call_offset];
        for (i = 0; i < callee->arity; i++) {
            freya_vm_push(vm, vm->options.jit->bits_value(
                                  callee->param_kinds[i], args[i]));
        }
        if (!freya_vm_enter_function(vm, (size_t)callee_index,
                                     callee->arity, NULL,
                                     (size_t)-1, NULL, span)) {
            context->error_code = FREYA_JIT_ERROR_VM_FAILED;
            return 0;
        }
        result = freya_vm_pop(vm);
        freya_vm_drain_finalizers(vm);
        if (vm->failed || vm->exited) {
            context->error_code = FREYA_JIT_ERROR_VM_FAILED;
            freya_value_release(result);
            return 0;
        }
        bits = vm->options.jit->value_bits(result);
        freya_value_release(result);
        return bits;
    }
    vm->call_counts[callee_index]++;
    if (vm->jit_state[callee_index] == 0) {
        freya_vm_maybe_compile(vm, (size_t)callee_index);
    }
    if (vm->jit_cache[callee_index].kind == FREYA_JIT_SCALAR) {
        return freya_vm_invoke_native(vm, (size_t)callee_index, args);
    }
    if (vm->jit_cache[callee_index].kind == FREYA_JIT_GENERAL) {
        /* Scalar-signature callee with a heap body: materialize the
           scalar arguments as values and enter the general frame. */
        FreyaValue result;
        for (i = 0; i < callee->arity; i++) {
            freya_vm_push(
                vm, vm->options.jit->bits_value(callee->param_kinds[i], args[i]));
        }
        result = freya_vm_invoke_general(vm, (size_t)callee_index, callee->arity,
                                NULL, (size_t)-1, NULL);
        freya_vm_drain_finalizers(vm);
        if (vm->failed || vm->exited) {
            context->error_code = FREYA_JIT_ERROR_VM_FAILED;
            freya_value_release(result);
            return 0;
        }
        bits = vm->options.jit->value_bits(result);
        freya_value_release(result);
        return bits;
    }
    saved_frames = vm->frame_count;
    freya_vm_ensure_stack(vm, callee->max_locals + 64);
    vm->frames[vm->frame_count].function = callee;
    vm->frames[vm->frame_count].ip = 0;
    vm->frames[vm->frame_count].base = vm->stack_count;
    vm->frames[vm->frame_count].writeback_slot = (size_t)-1;
    vm->frames[vm->frame_count].writeback_value = NULL;
    vm->frame_count++;
    vm->call_depth++;
    for (i = 0; i < callee->arity; i++) {
        freya_vm_push(vm, vm->options.jit->bits_value(callee->param_kinds[i], args[i]));
    }
    for (i = callee->arity; i < callee->max_locals; i++) {
        freya_vm_push(vm, freya_value_void());
    }
    freya_vm_execute(vm, saved_frames);
    freya_vm_drain_finalizers(vm);
    if (vm->failed || vm->exited) {
        context->error_code = FREYA_JIT_ERROR_VM_FAILED;
        return 0;
    }
    /* The RETURN opcode pushes the result for the caller,
       except for the outermost frame, whose result lands in
       vm->result. A scalar-JIT caller has no VM frame, so
       the callee frame entered here is outermost and its
       result must be read from vm->result, never popped
       from the empty stack. */
    if (saved_frames == 0) {
        value = vm->result;
        vm->result = freya_value_void();
    } else {
        value = freya_vm_pop(vm);
    }
    bits = vm->options.jit->value_bits(value);
    freya_value_release(value);
    return bits;
}





/* Called from scalar native code for print, the one scalar
   builtin that observes the program. Eligibility proved the
   operand kind (packed above the builtin id), so the value is
   materialized exactly as the VM builtin handler would see it
   and that handler runs unchanged: formatting and the
   per-print flush are the VM semantics by construction, not a
   second implementation. Finalizers drain before and after,
   at the same points the VM drains between instructions and
   a scalar call boundary drains. A recorded failure (a
   finalizer that failed or exited) reports through the
   context error fields exactly as the call helper reports it.
   Assert needs no helper: eligibility proved a boolean
   operand with no message, so native code tests the bits and
   records the assertion error directly, exactly as a direct
   scalar call already relies on the finalizer queue being
   drained at the boundary that entered scalar code. */
void freya_jit_scalar_builtin_helper(FreyaJitContext *context,
                                     int64_t bits, int packed,
                                     int caller_index,
                                     int call_offset) {
    FreyaVm *vm = (FreyaVm *)context->vm;
    FreyaBuiltin builtin = (FreyaBuiltin)(packed & 0xff);
    FreyaTypeKind kind = (FreyaTypeKind)((packed >> 8) & 0xff);
    FreyaSpan span = vm->program->functions[caller_index]
                         .chunk.spans[call_offset];
    freya_vm_drain_finalizers(vm);
    if (vm->failed || vm->exited) {
        context->error_code = FREYA_JIT_ERROR_VM_FAILED;
        context->error_function = caller_index;
        context->error_offset = call_offset;
        return;
    }
    freya_vm_push(vm, vm->options.jit->bits_value(kind, bits));
    freya_vm_call_builtin(vm, builtin, 1, span);
    /* The builtin pushed its void result; scalar native code
       holds the result as bits, so the value slot is dropped. */
    freya_value_release(freya_vm_pop(vm));
    freya_vm_drain_finalizers(vm);
    if (vm->failed || vm->exited) {
        context->error_code = FREYA_JIT_ERROR_VM_FAILED;
        context->error_function = caller_index;
        context->error_offset = call_offset;
    }
}
