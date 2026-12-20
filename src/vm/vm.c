#include "vm/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "core/utf8.h"
#include "freya/gc.h"
#include "freya/value.h"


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

void freya_vm_ensure_stack(Vm *vm, size_t extra) {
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

void freya_vm_runtime_error(Vm *vm, FreyaSpan span, const char *message) {
    if (!vm->failed) {
        if (vm->frame_count > 0) {
            vm->diags->current_file =
                vm->frames[vm->frame_count - 1].function->file;
        }
        freya_diag_add(vm->arena, vm->diags, span, "%s", message);
        vm->diags->current_file = NULL;
    }
    vm->failed = 1;
}

static void runtime_error_at(Vm *vm, const FreyaCompiledFunction *function,
                             FreyaSpan span, const char *message) {
    if (!vm->failed) {
        vm->diags->current_file = function->file;
        freya_diag_add(vm->arena, vm->diags, span, "%s", message);
        vm->diags->current_file = NULL;
    }
    vm->failed = 1;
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
    }
    return 0;
}


static void unwind(Vm *vm) {
    while (vm->stack_count > 0) {
        freya_value_release(freya_vm_pop(vm));
    }
    vm->frame_count = 0;
}

void freya_vm_execute(Vm *vm, size_t stop_frame_count);

/* Kind of a compiled function, FREYA_JIT_NONE when no JIT
   interface was supplied or compilation declined. */
static FreyaJitKind jit_code_kind(const Vm *vm,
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
static void jit_compile_osr(Vm *vm, size_t index, int osr) {
    if (vm->jit_state[index] != 0) {
        return;
    }
    vm->jit_codes[index] =
        osr && vm->options.jit->compile_osr != NULL
            ? vm->options.jit->compile_osr(vm->program, index)
            : vm->options.jit->compile(vm->program, index);
    vm->jit_state[index] = vm->jit_codes[index] != NULL ? 1 : 2;
    vm->jit_osr_ready[index] =
        vm->jit_codes[index] != NULL &&
        (osr || jit_code_kind(vm, vm->jit_codes[index]) ==
                    FREYA_JIT_GENERAL);
    if (jit_code_kind(vm, vm->jit_codes[index]) == FREYA_JIT_SCALAR) {
        FreyaJitEntry entry = vm->options.jit->code_entry(vm->jit_codes[index]);
        memcpy(&vm->jit_scalar_entries[index], &entry, sizeof entry);
    }
    if (vm->jit_codes[index] != NULL && vm->stats != NULL) {
        vm->stats->jit_compiled++;
    }
}

static void jit_compile(Vm *vm, size_t index) {
    jit_compile_osr(vm, index, 0);
}

void freya_vm_maybe_compile(Vm *vm, size_t index) {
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
static void jit_compile_main_eagerly(Vm *vm, size_t index) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    if (!vm->options.jit_enabled || vm->options.jit == NULL ||
        vm->options.debug_hook != NULL || function->is_generator ||
        !chunk_has_backward_jump(&function->chunk)) {
        return;
    }
    jit_compile(vm, index);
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
    case FREYA_JIT_ERROR_RECURSION_LIMIT:
        return "recursion limit exceeded (256 nested calls)";
    default:
        return "runtime error";
    }
}

void freya_vm_translate_jit_error(Vm *vm) {
    if (vm->jit_ctx.error_code != FREYA_JIT_OK &&
        vm->jit_ctx.error_code != FREYA_JIT_ERROR_VM_FAILED &&
        !vm->failed) {
        const FreyaCompiledFunction *function =
            &vm->program->functions[vm->jit_ctx.error_function];
        runtime_error_at(
            vm, function,
            function->chunk.spans[vm->jit_ctx.error_offset],
            jit_error_message(vm->jit_ctx.error_code));
    }
}

/* Enters native code. Caller has checked the depth limit; this
   accounts the native frame and translates a recorded JIT error
   into a diagnostic exactly once. */
FREYA_CALLS_GENERATED_CODE
int64_t freya_vm_invoke_native(Vm *vm, size_t index, const int64_t *args) {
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
static FreyaValue *jit_frame_buffer_acquire(Vm *vm, size_t capacity,
                                            size_t *capacity_out) {
    size_t i;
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

static void jit_frame_buffer_release(Vm *vm, FreyaValue *slots,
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

FREYA_CALLS_GENERATED_CODE
static FreyaValue invoke_general(Vm *vm, size_t index, size_t argc,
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
    size_t capacity = callee->max_locals +
                      vm->options.jit->code_max_stack(vm->jit_codes[index]) + 64;
    size_t i;
    FreyaValue result = freya_value_void();
    memset(&frame, 0, sizeof frame);
    frame.slots = jit_frame_buffer_acquire(vm, capacity, &capacity);
    frame.capacity = capacity;
    frame.locals = callee->max_locals;
    frame.function_index = index;
    frame.result = freya_value_void();
    frame.count_ptr = &vm->stack_count;
    /* A void value is all zero bytes (kind 0). */
    memset(frame.slots, 0,
           callee->max_locals * sizeof *frame.slots);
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
    }
    if (writeback_value != NULL) {
        frame.writeback_value = writeback_value;
    } else if (writeback_slot != (size_t)-1 && saved_frames > 0) {
        frame.writeback_value =
            &saved_stack[vm->frames[saved_frames - 1].base +
                         writeback_slot];
    }
    frame.sp = frame.slots + callee->max_locals;
    vm->stack = frame.slots;
    vm->stack_count = callee->max_locals;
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
    vm->options.jit->code_general_entry(vm->jit_codes[index])(&vm->jit_ctx,
                                                       &frame);
    if (frame.returned && !vm->failed) {
        result = frame.result;
    } else {
        size_t owned = (size_t)(frame.sp - frame.slots);
        for (i = 0; i < owned; i++) {
            freya_value_release(frame.slots[i]);
        }
        if (frame.returned) {
            freya_value_release(frame.result);
        }
    }
    jit_frame_buffer_release(vm, frame.slots, frame.capacity);
    vm->stack = saved_stack;
    vm->stack_count = saved_count - argc;
    vm->stack_capacity = saved_capacity;
    vm->frame_count = saved_frames;
    vm->call_depth = saved_depth;
    freya_vm_translate_jit_error(vm);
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
static void osr_finish_frame(Vm *vm, size_t base, FreyaValue result) {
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
static void osr_transfer_general(Vm *vm, size_t index, size_t target) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    Frame *frame = &vm->frames[vm->frame_count - 1];
    size_t base = frame->base;
    size_t copied = vm->stack_count - base;
    size_t capacity = function->max_locals +
                      vm->options.jit->code_max_stack(
                          vm->jit_codes[index]) +
                      64;
    FreyaValue *saved_stack = vm->stack;
    size_t saved_capacity = vm->stack_capacity;
    size_t saved_frames = vm->frame_count;
    size_t saved_depth = vm->call_depth;
    FreyaValue *writeback_value = frame->writeback_value;
    FreyaJitFrame jit_frame;
    FreyaValue result = freya_value_void();
    size_t i;
    if (capacity < copied + 64) {
        capacity = copied + 64;
    }
    if (writeback_value == NULL &&
        frame->writeback_slot != (size_t)-1 && saved_frames > 1) {
        writeback_value =
            &saved_stack[vm->frames[saved_frames - 2].base +
                         frame->writeback_slot];
    }
    memset(&jit_frame, 0, sizeof jit_frame);
    jit_frame.slots = jit_frame_buffer_acquire(vm, capacity, &capacity);
    jit_frame.capacity = capacity;
    jit_frame.locals = function->max_locals;
    jit_frame.function_index = index;
    jit_frame.writeback_value = writeback_value;
    jit_frame.result = freya_value_void();
    jit_frame.yield_value = freya_value_void();
    jit_frame.count_ptr = &vm->stack_count;
    jit_frame.resume_offset = target;
    memcpy(jit_frame.slots, saved_stack + base,
           copied * sizeof *jit_frame.slots);
    jit_frame.sp = jit_frame.slots + copied;
    vm->stack = jit_frame.slots;
    vm->stack_count = copied;
    vm->stack_capacity = capacity;
    frame->base = 0;
    frame->ip = target;
    frame->writeback_slot = (size_t)-1;
    frame->writeback_value = NULL;
    if (vm->stats != NULL) {
        vm->stats->jit_calls++;
    }
    vm->options.jit->code_general_entry(vm->jit_codes[index])(
        &vm->jit_ctx, &jit_frame);
    if (jit_frame.returned && !vm->failed) {
        result = jit_frame.result;
    } else {
        size_t owned = (size_t)(jit_frame.sp - jit_frame.slots);
        for (i = 0; i < owned; i++) {
            freya_value_release(jit_frame.slots[i]);
        }
        if (jit_frame.returned) {
            freya_value_release(jit_frame.result);
        }
        if (jit_frame.suspended) {
            /* Unreachable: only generator bodies yield, and they
               never transfer. Release to keep ownership exact. */
            freya_value_release(jit_frame.yield_value);
        }
    }
    jit_frame_buffer_release(vm, jit_frame.slots, jit_frame.capacity);
    vm->stack = saved_stack;
    vm->stack_capacity = saved_capacity;
    vm->frame_count = saved_frames;
    vm->call_depth = saved_depth;
    freya_vm_translate_jit_error(vm);
    osr_finish_frame(vm, base, result);
}

FREYA_CALLS_GENERATED_CODE
static void osr_transfer_scalar(Vm *vm, size_t index, size_t target) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    Frame *frame = &vm->frames[vm->frame_count - 1];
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
    for (i = base; i < vm->stack_count; i++) {
        FreyaValue old = vm->stack[i];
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
static void osr_back_edge(Vm *vm, int32_t jump) {
    Frame *frame;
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
    if (jit_code_kind(vm, vm->jit_codes[index]) == FREYA_JIT_GENERAL) {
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
    Vm *vm = (Vm *)context->vm;
    const FreyaCompiledFunction *callee =
        &vm->program->functions[callee_index];
    size_t saved_frames;
    size_t i;
    FreyaValue value;
    int64_t bits;
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH) {
        context->error_code = FREYA_JIT_ERROR_RECURSION_LIMIT;
        context->error_function = caller_index;
        context->error_offset = call_offset;
        return 0;
    }
    if (callee->is_extern || callee->is_host) {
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
        if (vm->failed) {
            context->error_code = FREYA_JIT_ERROR_VM_FAILED;
            freya_value_release(result);
            return 0;
        }
        bits = vm->options.jit->value_bits(result);
        freya_value_release(result);
        return bits;
    }
    vm->call_counts[callee_index]++;
    freya_vm_maybe_compile(vm, (size_t)callee_index);
    if (jit_code_kind(vm, vm->jit_codes[callee_index]) ==
        FREYA_JIT_SCALAR) {
        return freya_vm_invoke_native(vm, (size_t)callee_index, args);
    }
    if (jit_code_kind(vm, vm->jit_codes[callee_index]) ==
        FREYA_JIT_GENERAL) {
        /* Scalar-signature callee with a heap body: materialize the
           scalar arguments as values and enter the general frame. */
        FreyaValue result;
        for (i = 0; i < callee->arity; i++) {
            freya_vm_push(
                vm, vm->options.jit->bits_value(callee->param_kinds[i], args[i]));
        }
        result = invoke_general(vm, (size_t)callee_index, callee->arity,
                                NULL, (size_t)-1, NULL);
        if (vm->failed) {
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
    if (vm->failed) {
        context->error_code = FREYA_JIT_ERROR_VM_FAILED;
        return 0;
    }
    value = freya_vm_pop(vm);
    bits = vm->options.jit->value_bits(value);
    freya_value_release(value);
    return bits;
}




int freya_vm_enter_function(Vm *vm, size_t index, size_t argc,
                            FreyaValue *closure_env,
                            size_t writeback_slot,
                            FreyaValue *writeback_value, FreyaSpan span) {
    const FreyaCompiledFunction *callee = &vm->program->functions[index];
    Frame *next;
    size_t i;
    if (vm->call_depth >= FREYA_MAX_CALL_DEPTH) {
        freya_vm_runtime_error(vm, span,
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
    if (callee->is_extern) {
        freya_vm_call_extern(vm, index, argc, span);
        return 1;
    }
    if (callee->is_host) {
        freya_vm_call_host(vm, index, argc, span);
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
    freya_vm_maybe_compile(vm, index);
    if (jit_code_kind(vm, vm->jit_codes[index]) == FREYA_JIT_GENERAL) {
        FreyaValue value = invoke_general(vm, index, argc, closure_env,
                                          writeback_slot,
                                          writeback_value);
        freya_vm_push(vm, value);
        return 1;
    }
    if (jit_code_kind(vm, vm->jit_codes[index]) == FREYA_JIT_SCALAR &&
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

FreyaValue freya_vm_call_sync(Vm *vm, size_t index, FreyaValue *args,
                              size_t argc, FreyaValue *closure_env,
                              FreyaValue *writeback_value, FreyaSpan span) {
    size_t saved_frames = vm->frame_count;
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
        freya_vm_execute(vm, saved_frames);
    }
    if (vm->failed) {
        return freya_value_void();
    }
    return freya_vm_pop(vm);
}

FreyaValue freya_vm_call_closure_sync(Vm *vm, FreyaValue closure,
                                      FreyaValue *args, size_t argc,
                                      FreyaSpan span) {
    size_t index = (size_t)closure.array->items[0].int_value;
    return freya_vm_call_sync(vm, index, args, argc, &closure, NULL, span);
}

static inline void exec_call(Vm *vm, Frame *frame,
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


int freya_vm_has_capability(Vm *vm, unsigned capability, FreyaSpan span,
                            const char *what) {
    if ((vm->capabilities & capability) != 0) {
        return 1;
    }
    {
        char message[192];
        snprintf(message, sizeof message,
                 "%s is disabled by the embedding capability sandbox",
                 what);
        freya_vm_runtime_error(vm, span, message);
    }
    return 0;
}

void freya_vm_execute(Vm *vm, size_t stop_frame_count) {
    while (vm->frame_count > stop_frame_count && !vm->failed &&
           !vm->suspended) {
        Frame *frame = &vm->frames[vm->frame_count - 1];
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
                    vm, span,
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
            freya_vm_push(vm, freya_value_bool(1));
            break;
        case FREYA_OPCODE_FALSE:
            freya_vm_push(vm, freya_value_bool(0));
            break;
        case FREYA_OPCODE_LOAD_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue value = vm->stack[frame->base + slot];
            if (value.kind == FREYA_TYPE_CELL) {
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
        case FREYA_OPCODE_MAKE_CELL: {
            FreyaValue value = freya_vm_pop(vm);
            FreyaValue cell = freya_value_heap(FREYA_TYPE_CELL, 1);
            cell.array->items[0] = value;
            freya_vm_push(vm, cell);
            break;
        }
        case FREYA_OPCODE_STORE_LOCAL: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            FreyaValue value = freya_vm_pop(vm);
            FreyaValue *target = &vm->stack[frame->base + slot];
            /* Store before releasing the old value: release can
               collect synchronously, and a stale heap slot (a cell)
               still holding the old value would make trial
               deletion subtract that edge twice. */
            if (target->kind == FREYA_TYPE_CELL &&
                value.kind != FREYA_TYPE_CELL) {
                FreyaValue old = target->array->items[0];
                target->array->items[0] = value;
                freya_value_release(old);
            } else {
                FreyaValue old = *target;
                *target = value;
                freya_value_release(old);
            }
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
            if (target->kind == FREYA_TYPE_CELL) {
                target = &target->array->items[0];
            }
            target->int_value++;
            break;
        }
        case FREYA_OPCODE_POP:
            freya_value_release(freya_vm_pop(vm));
            break;
        case FREYA_OPCODE_DUP:
            freya_vm_push(vm, freya_value_retain(vm->stack[vm->stack_count - 1]));
            break;
        case FREYA_OPCODE_ADD_INT:
        case FREYA_OPCODE_SUB_INT:
        case FREYA_OPCODE_MUL_INT:
        case FREYA_OPCODE_DIV_INT:
        case FREYA_OPCODE_MOD_INT:
        case FREYA_OPCODE_NEG_INT:
        case FREYA_OPCODE_BIT_AND_INT:
        case FREYA_OPCODE_BIT_OR_INT:
        case FREYA_OPCODE_BIT_XOR_INT:
        case FREYA_OPCODE_BIT_NOT_INT:
        case FREYA_OPCODE_SHL_INT:
        case FREYA_OPCODE_SHR_INT:
        case FREYA_OPCODE_POW_INT:
        case FREYA_OPCODE_FLOOR_DIV_INT:
            freya_vm_op_int_arithmetic(vm, opcode, span);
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
        case FREYA_OPCODE_CONTAINS_INT:
        case FREYA_OPCODE_CONTAINS_FLOAT:
        case FREYA_OPCODE_CONTAINS_BOOL:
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
            freya_vm_push(vm, freya_value_range(start.int_value, end.int_value,
                                       inclusive));
            break;
        }
        case FREYA_OPCODE_RANGE_START:
        case FREYA_OPCODE_RANGE_END:
        case FREYA_OPCODE_RANGE_INCLUSIVE: {
            FreyaValue range = freya_vm_pop(vm);
            if (opcode == FREYA_OPCODE_RANGE_START) {
                freya_vm_push(vm, freya_value_int(range.range_start));
            } else if (opcode == FREYA_OPCODE_RANGE_END) {
                freya_vm_push(vm, freya_value_int(range.range_end));
            } else {
                freya_vm_push(vm, freya_value_bool(range.range_inclusive));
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
               captured-var cell slot) and the operand temporary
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
                FreyaValue *held = target->kind == FREYA_TYPE_CELL
                                       ? &target->array->items[0]
                                       : target;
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
            freya_vm_push(vm, freya_value_bool(!operand.bool_value));
            break;
        }
        case FREYA_OPCODE_EQ_INT:
        case FREYA_OPCODE_NE_INT:
        case FREYA_OPCODE_LT_INT:
        case FREYA_OPCODE_LE_INT:
        case FREYA_OPCODE_GT_INT:
        case FREYA_OPCODE_GE_INT:
        case FREYA_OPCODE_EQ_FLOAT:
        case FREYA_OPCODE_NE_FLOAT:
        case FREYA_OPCODE_LT_FLOAT:
        case FREYA_OPCODE_LE_FLOAT:
        case FREYA_OPCODE_GT_FLOAT:
        case FREYA_OPCODE_GE_FLOAT:
        case FREYA_OPCODE_EQ_BOOL:
        case FREYA_OPCODE_NE_BOOL:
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
            osr_back_edge(vm, jump);
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE: {
            int32_t jump = read_i32(chunk, &frame->ip);
            FreyaValue condition = freya_vm_pop(vm);
            if (!condition.bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
                osr_back_edge(vm, jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_FALSE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (!vm->stack[vm->stack_count - 1].bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
                osr_back_edge(vm, jump);
            }
            break;
        }
        case FREYA_OPCODE_JUMP_IF_TRUE_KEEP: {
            int32_t jump = read_i32(chunk, &frame->ip);
            if (vm->stack[vm->stack_count - 1].bool_value) {
                frame->ip = (size_t)((int64_t)frame->ip + jump);
                osr_back_edge(vm, jump);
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
            freya_vm_call_core_method(vm, frame, method, argc,
                                      writeback, aux, span);
            break;
        }
        case FREYA_OPCODE_MAKE_DYN: {
            uint8_t mode = chunk->code[frame->ip++];
            uint16_t count = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_make_dyn(vm, mode, chunk, frame->ip, count);
            frame->ip += (size_t)count * 2;
            break;
        }
        case FREYA_OPCODE_CALL_DYN: {
            uint16_t slot = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t argc = freya_vm_read_u16(chunk, &frame->ip);
            uint8_t var_self = chunk->code[frame->ip++];
            freya_vm_call_dyn(vm, slot, argc, var_self, span);
            break;
        }
        case FREYA_OPCODE_CALL_STD: {
            FreyaStdFn id = (FreyaStdFn)chunk->code[frame->ip++];
            size_t argc = chunk->code[frame->ip++];
            size_t enum_index = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_call_std(vm, id, argc, enum_index, span);
            break;
        }
        case FREYA_OPCODE_TO_STRING_INT:
        case FREYA_OPCODE_TO_STRING_FLOAT:
        case FREYA_OPCODE_TO_STRING_BOOL:
        case FREYA_OPCODE_TO_STRING_CHAR:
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
        case FREYA_OPCODE_RETURN: {
            FreyaValue value = freya_vm_pop(vm);
            size_t i;
            FreyaValue self_value = vm->stack[frame->base];
            if (self_value.kind == FREYA_TYPE_CELL) {
                self_value = self_value.array->items[0];
            }
            /* The writeback target can be a heap slot (iterator or
               dyn state, a cell): store the copy before releasing
               the old value, which can collect synchronously. */
            if (frame->writeback_value != NULL) {
                FreyaValue self_copy = freya_value_retain(self_value);
                FreyaValue old = *frame->writeback_value;
                *frame->writeback_value = self_copy;
                freya_value_release(old);
            } else if (frame->writeback_slot != (size_t)-1 &&
                       vm->frame_count > 1) {
                Frame *caller = &vm->frames[vm->frame_count - 2];
                FreyaValue self_copy = freya_value_retain(self_value);
                FreyaValue *target =
                    &vm->stack[caller->base + frame->writeback_slot];
                if (target->kind == FREYA_TYPE_CELL) {
                    FreyaValue old = target->array->items[0];
                    target->array->items[0] = self_copy;
                    freya_value_release(old);
                } else {
                    FreyaValue old = *target;
                    *target = self_copy;
                    freya_value_release(old);
                }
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
            for (i = frame->base; i < vm->stack_count; i++) {
                FreyaValue old = vm->stack[i];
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
        case FREYA_OPCODE_BUILD_TUPLE:
            freya_vm_op_build_tuple(
                vm, freya_vm_read_u16(chunk, &frame->ip));
            break;
        case FREYA_OPCODE_INDEX_LOAD:
            freya_vm_op_index_load(vm, span);
            break;
        case FREYA_OPCODE_FIELD_LOAD:
            freya_vm_op_field_load(
                vm, freya_vm_read_u16(chunk, &frame->ip));
            break;
        case FREYA_OPCODE_STORE_PATH: {
            uint16_t root = freya_vm_read_u16(chunk, &frame->ip);
            uint16_t steps = freya_vm_read_u16(chunk, &frame->ip);
            freya_vm_op_store_path(vm, frame->base, chunk, frame->ip,
                                   root, steps, span);
            frame->ip += (size_t)steps * 3;
            break;
        }
        case FREYA_OPCODE_AWAIT: {
            FreyaValue future = freya_vm_pop(vm);
            if (vm->frame_count != 1 || !frame->function->is_async) {
                freya_value_release(future);
                freya_vm_runtime_error(vm, span,
                                       "await outside an async function");
            } else if (future.kind != FREYA_TYPE_FUTURE &&
                       future.kind != FREYA_TYPE_TASK) {
                freya_value_release(future);
                freya_vm_runtime_error(vm, span,
                                       "await of a non-future value");
            } else {
                int64_t state = future.array->items[0].int_value;
                if (state == 3) { /* ready */
                    FreyaValue result =
                        freya_value_retain(future.array->items[5]);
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
                    freya_value_release(future);
                    freya_vm_runtime_error(vm, span, message);
                    freya_vm_push(vm, freya_value_void());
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
                freya_vm_runtime_error(vm, span,
                                       "yield outside a generator");
            } else {
                vm->yield_value = freya_vm_pop(vm);
                vm->suspended = 1;
            }
            break;
        case FREYA_OPCODE_COUNT:
        default:
            freya_vm_runtime_error(vm, span, "invalid bytecode instruction");
            break;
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
static void memory_cap_handler(void *userdata) {
    longjmp(*(jmp_buf *)userdata, 1);
}

void freya_vm_cap_roots_push(FreyaVm *vm, const FreyaValue *values,
                             size_t count) {
    size_t i;
    if (vm->cap_root_count + count > vm->cap_root_capacity) {
        vm->cap_root_capacity =
            (vm->cap_root_count + count) * 2 + 8;
        vm->cap_roots = (FreyaValue *)freya_vm_xrealloc(
            vm->cap_roots,
            vm->cap_root_capacity * sizeof *vm->cap_roots);
    }
    for (i = 0; i < count; i++) {
        vm->cap_roots[vm->cap_root_count++] = values[i];
    }
}

void freya_vm_cap_roots_pop(FreyaVm *vm, size_t count) {
    vm->cap_root_count -= count;
}

/* Marks the top count roots released, so recovery does not
   release them again when a later release in the same handler
   triggers the cap. */
void freya_vm_cap_roots_clear(FreyaVm *vm, size_t count) {
    size_t i;
    for (i = 0; i < count; i++) {
        vm->cap_roots[vm->cap_root_count - count + i] =
            freya_value_void();
    }
}

static void vm_init(Vm *vm, FreyaArena *arena,
                    const FreyaCompiledProgram *program,
                    FreyaDiagList *diags, FILE *out,
                    FreyaVmOptions options, FreyaVmStats *stats) {
    memset(vm, 0, sizeof *vm);
    vm->arena = arena;
    vm->program = program;
    vm->diags = diags;
    vm->out = out;
    vm->options = options;
    vm->stats = stats;
    vm->result = freya_value_void();
    vm->yield_value = freya_value_void();
    vm->rng_state = UINT64_C(0x9E3779B97F4A7C15);
    vm->jit_ctx.vm = vm;
    if (stats != NULL) {
        memset(stats, 0, sizeof *stats);
    }
    vm->call_counts = (size_t *)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->call_counts);
    vm->jit_codes = (FreyaJitCode **)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->jit_codes);
    vm->jit_scalar_entries = (void **)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->jit_scalar_entries);
    vm->jit_state = (uint8_t *)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->jit_state);
    vm->back_edge_counts = (size_t *)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->back_edge_counts);
    vm->jit_osr_ready = (uint8_t *)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->jit_osr_ready);
    /* Zero bytes are 0 counts, NULL code pointers, and state 0. */
    memset(vm->call_counts, 0,
           program->function_count * sizeof *vm->call_counts);
    memset(vm->jit_codes, 0,
           program->function_count * sizeof *vm->jit_codes);
    memset(vm->jit_scalar_entries, 0,
           program->function_count * sizeof *vm->jit_scalar_entries);
    memset(vm->jit_state, 0,
           program->function_count * sizeof *vm->jit_state);
    memset(vm->back_edge_counts, 0,
           program->function_count * sizeof *vm->back_edge_counts);
    memset(vm->jit_osr_ready, 0,
           program->function_count * sizeof *vm->jit_osr_ready);
    vm->capabilities = options.capabilities == 0
                           ? FREYA_CAP_ALL
                           : options.capabilities;
    vm->budget_remaining = options.instruction_budget == 0
                               ? (size_t)-1
                               : options.instruction_budget;
    if (options.instruction_budget != 0) {
        /* Native loops do not count instructions; a budgeted
           run stays on the bytecode VM so the cap is exact. */
        vm->options.jit_enabled = 0;
    }
    freya_runtime_set_memory_cap(options.memory_cap);
    if (options.memory_cap_jump != NULL) {
        freya_runtime_set_memory_cap_handler(memory_cap_handler,
                                             options.memory_cap_jump);
    }
    freya_vm_register_native_finalizers();
    vm->jit_ctx.depth_ptr = &vm->call_depth;
    vm->jit_ctx.scalar_entries = vm->jit_scalar_entries;
    vm->jit_ctx.jit_calls_ptr =
        stats != NULL ? &stats->jit_calls : NULL;
}

/* Runs one zero-argument entry function (main, a test, setup, or
   teardown). Returns its int result (0 for void), the std.exit
   code, or 1 on a runtime error (diagnostic appended). Failure
   state is cleared before returning, so a following entry in the
   same VM (teardown after a failing test) runs and reports its
   own diagnostics. Main (is_main) compiles eagerly when it
   contains a loop; test phases keep the call-count threshold, so
   a suite of many small tests pays no per-test compile cost. */
static int vm_run_entry(Vm *vm, size_t index, int is_main) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    int status;
    size_t i;
    vm->failed = 0;
    vm->exited = 0;
    vm->exit_code = 0;
    vm->jit_ctx.error_code = FREYA_JIT_OK;
    vm->result = freya_value_void();
    vm->call_counts[index]++;
    if (is_main) {
        jit_compile_main_eagerly(vm, index);
    }
    freya_vm_maybe_compile(vm, index);
    if (jit_code_kind(vm, vm->jit_codes[index]) == FREYA_JIT_GENERAL) {
        vm->result = invoke_general(vm, index, 0, NULL, (size_t)-1,
                                    NULL);
    } else if (vm->jit_codes[index] != NULL) {
        int64_t bits = freya_vm_invoke_native(vm, index, NULL);
        if (!vm->failed) {
            vm->result =
                vm->options.jit->bits_value(function->return_kind, bits);
        }
    } else {
        freya_vm_ensure_stack(vm, function->max_locals + 64);
        for (i = 0; i < function->max_locals; i++) {
            freya_vm_push(vm, freya_value_void());
        }
        vm->frames[0].function = function;
        vm->frames[0].ip = 0;
        vm->frames[0].base = 0;
        vm->frames[0].writeback_slot = (size_t)-1;
        vm->frames[0].writeback_value = NULL;
        vm->frame_count = 1;
        vm->call_depth = 1;
        freya_vm_execute(vm, 0);
    }
    if (vm->failed) {
        unwind(vm);
        freya_value_release(vm->result);
        status = vm->exited ? vm->exit_code : 1;
    } else {
        status = vm->result.kind == FREYA_TYPE_INT
                     ? (int)vm->result.int_value
                     : 0;
        freya_value_release(vm->result);
    }
    vm->result = freya_value_void();
    vm->failed = 0;
    vm->exited = 0;
    vm->exit_code = 0;
    vm->frame_count = 0;
    vm->call_depth = 0;
    vm->stack_count = 0;
    vm->jit_ctx.error_code = FREYA_JIT_OK;
    return status;
}

static void vm_finish(Vm *vm) {
    size_t i;
    for (i = 0; i < vm->program->function_count; i++) {
        if (vm->options.jit != NULL) {
            vm->options.jit->code_free(vm->jit_codes[i]);
        }
    }
    for (i = 0; i < vm->jit_frame_pool_count; i++) {
        free(vm->jit_frame_pool[i]);
    }
    free(vm->jit_codes);
    free(vm->jit_scalar_entries);
    free(vm->jit_state);
    free(vm->jit_osr_ready);
    free(vm->back_edge_counts);
    free(vm->call_counts);
    {
        size_t q;
        for (q = vm->run_queue_head; q < vm->run_queue_count; q++) {
            freya_value_release(vm->run_queue[q]);
        }
        free(vm->run_queue);
    }
    free(vm->stack);
    free(vm->cap_roots);
    freya_vm_ffi_finish(vm);
    if (vm->options.memory_cap_jump != NULL) {
        freya_runtime_set_memory_cap_handler(NULL, NULL);
    }
    freya_runtime_set_memory_cap(0);
    /* Final collection: unreachable cycles dropped by the program are
       reclaimed before exit, on success and error paths alike. */
    freya_gc_collect();
}

int freya_vm_run_session_chunk(FreyaArena *arena,
                               const FreyaCompiledProgram *program,
                               size_t function_index,
                               FreyaDiagList *diags, FILE *out,
                               FreyaVmOptions options,
                               FreyaValue **locals,
                               size_t *local_count) {
    Vm vm;
    const FreyaCompiledFunction *function;
    int status;
    size_t i;
    if (function_index >= program->function_count) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "no such session chunk function");
        return 1;
    }
    function = &program->functions[function_index];
    vm_init(&vm, arena, program, diags, out, options, NULL);
    vm.session_frame = 1;
    /* The chunk frame's locals are the session locals, padded
       with void to the function's slot count. The chunk itself
       runs on the VM; callees follow the JIT options. */
    freya_vm_ensure_stack(&vm, function->max_locals + 64);
    for (i = 0; i < function->max_locals; i++) {
        freya_vm_push(&vm, i < *local_count ? (*locals)[i]
                                            : freya_value_void());
    }
    for (i = function->max_locals; i < *local_count; i++) {
        freya_value_release((*locals)[i]);
    }
    free(*locals);
    *locals = NULL;
    *local_count = 0;
    vm.frames[0].function = function;
    vm.frames[0].ip = 0;
    vm.frames[0].base = 0;
    vm.frames[0].writeback_slot = (size_t)-1;
    vm.frames[0].writeback_value = NULL;
    vm.frame_count = 1;
    vm.call_depth = 1;
    freya_vm_execute(&vm, 0);
    if (vm.session_locals == NULL) {
        /* Failure before the chunk returned: the session locals
           are still at the bottom of the stack, below any callee
           frames and temporaries. Extract them, then unwind
           releases everything else exactly once. */
        size_t count = function->max_locals;
        vm.session_locals = (FreyaValue *)freya_vm_xrealloc(
            NULL, (count == 0 ? 1 : count) *
                      sizeof *vm.session_locals);
        for (i = 0; i < count; i++) {
            vm.session_locals[i] = vm.stack[i];
            vm.stack[i] = freya_value_void();
        }
        vm.session_local_count = count;
    }
    if (vm.failed) {
        unwind(&vm);
        status = vm.exited ? vm.exit_code : 1;
    } else {
        status = 0;
    }
    freya_value_release(vm.result);
    *locals = vm.session_locals;
    *local_count = vm.session_local_count;
    vm_finish(&vm);
    return status;
}

int freya_vm_run_with_options(FreyaArena *arena,
                              const FreyaCompiledProgram *program,
                              FreyaDiagList *diags, FILE *out,
                              FreyaVmOptions options,
                              FreyaVmStats *stats) {
    Vm vm;
    int status;
    if (program->main_index < 0) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "program has no main function");
        freya_gc_collect();
        return 1;
    }
    vm_init(&vm, arena, program, diags, out, options, stats);
    status = vm_run_entry(&vm, (size_t)program->main_index, 1);
    vm_finish(&vm);
    return status;
}

int freya_vm_run_test(FreyaArena *arena,
                      const FreyaCompiledProgram *program,
                      size_t test_index, FreyaDiagList *diags, FILE *out,
                      FreyaVmOptions options) {
    Vm vm;
    const FreyaCompiledTest *test;
    int status = 0;
    if (test_index >= program->test_count) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "no such test");
        return 1;
    }
    test = &program->tests[test_index];
    vm_init(&vm, arena, program, diags, out, options, NULL);
    /* Setup, test, and teardown share one VM so setup can seed the
       RNG or prepare files the test observes. A setup failure
       skips the test body; teardown always runs, and its failure
       fails the test even when the body passed. std.exit in any
       phase ends that phase only: the runner owns the process. */
    {
        const struct {
            int index;
            const char *phase;
            int only_if_passing;
        } phases[3] = {
            {test->setup_index, "setup", 0},
            {(int)test->function_index, "test", 1},
            {test->teardown_index, "teardown", 0},
        };
        size_t phase;
        for (phase = 0; phase < 3; phase++) {
            size_t diags_before;
            int phase_status;
            if (phases[phase].index < 0 ||
                (phases[phase].only_if_passing && status != 0)) {
                continue;
            }
            diags_before = diags->items.count;
            phase_status =
                vm_run_entry(&vm, (size_t)phases[phase].index, 0);
            if (phase_status != 0) {
                status = 1;
                if (diags->items.count == diags_before) {
                    /* std.exit(nonzero) carries no diagnostic. */
                    diags->current_file = test->file;
                    freya_diag_add(
                        arena, diags, freya_span_make(0, 0, 1, 1),
                        "%s exited with code %d", phases[phase].phase,
                        phase_status);
                    diags->current_file = NULL;
                }
            }
        }
    }
    vm_finish(&vm);
    return status;
}

int freya_vm_call_function(FreyaArena *arena,
                           const FreyaCompiledProgram *program,
                           FreyaDiagList *diags, FILE *out,
                           FreyaVmOptions options, size_t function_index,
                           FreyaValue *args, size_t argc,
                           FreyaValue *result_out) {
    Vm vm;
    int status;
    size_t i;
    *result_out = freya_value_void();
    if (function_index >= program->function_count) {
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "no such function");
        return 1;
    }
    vm_init(&vm, arena, program, diags, out, options, NULL);
    if (options.memory_cap_jump != NULL &&
        setjmp(*options.memory_cap_jump) != 0) {
        if (options.memory_cap_exceeded != NULL) {
            *options.memory_cap_exceeded = 1;
        }
        while (vm.cap_root_count > 0) {
            freya_value_release(
                vm.cap_roots[--vm.cap_root_count]);
        }
        unwind(&vm);
        freya_value_release(vm.result);
        vm_finish(&vm);
        freya_runtime_reset_accounting();
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "memory cap exceeded");
        return 1;
    }
    for (i = 0; i < argc; i++) {
        freya_vm_push(&vm, args[i]);
    }
    if (!freya_vm_enter_function(&vm, function_index, argc, NULL,
                                 (size_t)-1, NULL,
                                 freya_span_make(0, 0, 1, 1))) {
        for (i = 0; i < argc; i++) {
            freya_value_release(freya_vm_pop(&vm));
        }
    } else if (vm.frame_count > 0) {
        freya_vm_execute(&vm, 0);
    }
    if (vm.failed) {
        unwind(&vm);
        status = vm.exited ? vm.exit_code : 1;
        freya_value_release(vm.result);
    } else {
        status = 0;
        *result_out = vm.stack_count > 0 ? freya_vm_pop(&vm)
                                         : vm.result;
        vm.result = freya_value_void();
    }
    vm_finish(&vm);
    return status;
}

int freya_vm_call_closure(FreyaArena *arena,
                          const FreyaCompiledProgram *program,
                          FreyaDiagList *diags, FILE *out,
                          FreyaVmOptions options, FreyaValue closure,
                          FreyaValue *result_out) {
    Vm vm;
    int status;
    size_t index;
    *result_out = freya_value_void();
    if (closure.kind != FREYA_TYPE_FUNCTION) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
                       "thread entry is not a closure");
        return 1;
    }
    index = (size_t)closure.array->items[0].int_value;
    vm_init(&vm, arena, program, diags, out, options, NULL);
    if (!freya_vm_enter_function(&vm, index, 0, &closure, (size_t)-1,
                                 NULL, freya_span_make(0, 0, 1, 1))) {
        /* Depth failure already recorded. */
    } else if (vm.frame_count > 0) {
        freya_vm_execute(&vm, 0);
    }
    if (vm.failed) {
        unwind(&vm);
        status = vm.exited ? vm.exit_code : 1;
        freya_value_release(vm.result);
    } else {
        status = 0;
        *result_out = vm.stack_count > 0 ? freya_vm_pop(&vm)
                                         : vm.result;
        vm.result = freya_value_void();
    }
    vm_finish(&vm);
    return status;
}

int freya_vm_run(FreyaArena *arena, const FreyaCompiledProgram *program,
                 FreyaDiagList *diags, FILE *out) {
    FreyaVmOptions options;

    memset(&options, 0, sizeof options);
    options.jit_enabled = 1;
    options.jit_threshold = FREYA_JIT_DEFAULT_THRESHOLD;
    options.program_args = NULL;
    options.program_arg_count = 0;
    options.jit = NULL;
    return freya_vm_run_with_options(arena, program, diags, out, options,
                                     NULL);
}
