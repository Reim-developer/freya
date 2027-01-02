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

/* VM entry points: initialization, run/test/session drivers,
   and the memory-cap root registry. */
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

static void vm_init(FreyaVm *vm, FreyaArena *arena,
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
    vm->jit_cache = (FreyaVmJitCache *)freya_vm_xrealloc(
        NULL, (program->function_count == 0 ? 1
                                            : program->function_count) *
                  sizeof *vm->jit_cache);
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
    memset(vm->jit_cache, 0,
           program->function_count * sizeof *vm->jit_cache);
    /* 0 grants nothing; unknown bits grant nothing. A caller
       that wants every capability names FREYA_CAP_ALL. */
    vm->capabilities = options.capabilities & FREYA_CAP_ALL;
    vm->budget_remaining = options.instruction_budget == 0
                               ? (size_t)-1
                               : options.instruction_budget;
    if (options.instruction_budget != 0) {
        /* Native loops do not count instructions; a budgeted
           run stays on the bytecode VM so the cap is exact. */
        vm->options.jit_enabled = 0;
    }
    if (options.memory_cap != 0) {
        /* Cap recovery longjmps to the call boundary; it
           cannot unwind native frames, whose saved stack
           buffers would leak. A capped run stays on the
           bytecode VM, like a budgeted run. */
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
    vm->jit_ctx.finalizers_ptr =
        freya_gc_finalizer_pending_count();
    vm->jit_ctx.gc_roots_ptr = freya_gc_roots_count();
    vm->jit_ctx.gc_threshold_ptr = freya_gc_root_threshold();
    vm->jit_ctx.sort_guard_ptr = (void **)&vm->sort_guard;
    vm->jit_ctx.defers_ptr = (void **)&vm->defers;
    vm->jit_ctx.defer_count_ptr = &vm->defer_count;
    vm->jit_ctx.defer_capacity_ptr = &vm->defer_capacity;
    vm->jit_ctx.frame_count_ptr = &vm->frame_count;
}

/* Runs one zero-argument entry function (main, a test, setup, or
   teardown). Returns its integer result (0 for void), the exit
   code, or 1 on a runtime error (diagnostic appended). Failure
   state is cleared before returning, so a following entry in the
   same VM (teardown after a failing test) runs and reports its
   own diagnostics. Main (is_main) compiles eagerly when it
   contains a loop; test phases keep the call-count threshold, so
   a suite of many small tests pays no per-test compile cost. */
static int vm_run_entry(FreyaVm *vm, size_t index, int is_main) {
    const FreyaCompiledFunction *function =
        &vm->program->functions[index];
    int status;
    size_t i;
    vm->failed = 0;
    vm->exited = 0;
    vm->exit_code = 0;
    vm->sort_guard = NULL;
    vm->jit_ctx.error_code = FREYA_JIT_OK;
    vm->result = freya_value_void();
    vm->call_counts[index]++;
    if (is_main) {
        freya_vm_jit_compile_main_eagerly(vm, index);
    }
    freya_vm_maybe_compile(vm, index);
    if (vm->jit_cache[index].kind == FREYA_JIT_GENERAL) {
        vm->result = freya_vm_invoke_general(vm, index, 0, NULL, (size_t)-1,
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
        freya_vm_unwind(vm);
        freya_value_release(vm->result);
        status = vm->exited ? vm->exit_code : 1;
    } else {
        status = vm->result.kind == FREYA_TYPE_INTEGER
                     ? (int)vm->result.integer_value
                     : 0;
        freya_value_release(vm->result);
    }
    /* Cycle collection and generator-drop finalizers run
       before the phase ends, so cleanup timing and failure
       belong to this entry, not a later test phase or process
       shutdown. A cleanup failure or exit overrides a
       successful entry (including an integer result); after a
       failed or exited entry it is suppressed. */
    {
        int entry_failed = vm->failed;
        freya_vm_collect_and_drain(vm);
        if (!entry_failed && vm->failed) {
            status = vm->exited ? vm->exit_code : 1;
        }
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

/* Releases queued async state and destroys the reactor:
   run-queue and spawned references, channel waiters with
   their interest, then every reactor handle (tracked
   selects, armed timers, the async wakeup) with its
   closing callbacks, so no handle or interest outlives
   the VM. Queued file work still in flight is cancelled
   or detached by reactor destroy and discards its
   result, and an in-flight HTTPS transfer is removed
   from the libcurl multi handle; destroying the reactor
   never waits for either and never frees memory under a
   pool thread. */
static void vm_release_async(FreyaVm *vm) {
    size_t q;
    for (q = vm->run_queue_head; q < vm->run_queue_count; q++) {
        freya_value_release(vm->run_queue[q]);
    }
    vm->run_queue_head = vm->run_queue_count;
    freya_vm_channel_waiters_clear(vm);
    for (q = 0; q < vm->spawned_count; q++) {
        freya_value_release(vm->spawned[q]);
    }
    vm->spawned_count = 0;
    freya_vm_task_groups_clear(vm);
    freya_vm_reactor_destroy(vm);
}

/* Releases queued async state, collects cycles, and drains
   generator-drop finalizers while the VM (program, JIT, FFI,
   stack) is still whole, then frees the VM. With suppress
   set, cleanup runs but cannot replace the incoming status.
   The reactor is destroyed before the drain so futures its
   timer glue held release in time for their finalizers,
   and again after it because a finalizer may run block_on_task
   and create a fresh reactor with fresh pending work. */
static int vm_finish(FreyaVm *vm, int status, int suppress) {
    size_t i;
    vm_release_async(vm);
    if (suppress && !vm->failed) {
        vm->failed = 1;
    }
    freya_vm_collect_and_drain(vm);
    vm_release_async(vm);
    if (!suppress && vm->failed) {
        status = vm->exited ? vm->exit_code : 1;
    }
    for (i = 0; i < vm->program->function_count; i++) {
        if (vm->options.jit != NULL) {
            vm->options.jit->code_free(vm->jit_codes[i]);
        }
    }
    for (i = 0; i < vm->jit_frame_pool_count; i++) {
        free(vm->jit_frame_pool[i]);
    }
    free(vm->gen_scratch_frames);
    free(vm->gen_scratch_defers);
    free(vm->jit_codes);
    free(vm->jit_scalar_entries);
    free(vm->jit_state);
    free(vm->jit_osr_ready);
    free(vm->jit_cache);
    free(vm->back_edge_counts);
    free(vm->call_counts);
    free(vm->spawned);
    free(vm->run_queue);
    free(vm->poll_stack);
    free(vm->poll_saved_frames);
    {
        size_t w;
        for (w = 0; w < vm->channel_waiter_count; w++) {
            FreyaChannelWaiters *waiters =
                &vm->channel_waiters[w];
            free(waiters->senders);
            free(waiters->receivers);
        }
        free(vm->channel_waiters);
    }
    free(vm->stack);
    free(vm->defers);
    free(vm->cap_roots);
    freya_vm_ffi_finish(vm);
    if (vm->options.memory_cap_jump != NULL) {
        freya_runtime_set_memory_cap_handler(NULL, NULL);
    }
    freya_runtime_set_memory_cap(0);
    return status;
}

int freya_vm_drain_program_finalizers(
    FreyaArena *arena, const FreyaCompiledProgram *program,
    FreyaDiagList *diags, FILE *out, FreyaVmOptions options,
    int suppress) {
    FreyaVm vm;
    vm_init(&vm, arena, program, diags, out, options, NULL);
    if (suppress) {
        vm.failed = 1;
    }
    freya_vm_collect_and_drain(&vm);
    return vm_finish(&vm, 0, suppress);
}

int freya_vm_run_session_chunk(FreyaArena *arena,
                               const FreyaCompiledProgram *program,
                               size_t function_index,
                               FreyaDiagList *diags, FILE *out,
                               FreyaVmOptions options,
                               FreyaValue **locals,
                               size_t *local_count) {
    FreyaVm vm;
    const FreyaCompiledFunction *function;
    int status;
    size_t i;
    if (function_index >= program->function_count) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_RUNTIME_INVALID,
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
           frames and temporaries. Extract them, then freya_vm_unwind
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
        freya_vm_unwind(&vm);
        status = vm.exited ? vm.exit_code : 1;
    } else {
        status = 0;
    }
    freya_value_release(vm.result);
    *locals = vm.session_locals;
    *local_count = vm.session_local_count;
    return vm_finish(&vm, status, status != 0);
}

int freya_vm_run_with_options(FreyaArena *arena,
                              const FreyaCompiledProgram *program,
                              FreyaDiagList *diags, FILE *out,
                              FreyaVmOptions options,
                              FreyaVmStats *stats) {
    FreyaVm vm;
    int status;
    if (program->main_index < 0) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_RUNTIME_INVALID,
                       "program has no main function");
        freya_gc_collect();
        return 1;
    }
    vm_init(&vm, arena, program, diags, out, options, stats);
    status = vm_run_entry(&vm, (size_t)program->main_index, 1);
    return vm_finish(&vm, status, 0);
}

int freya_vm_run_test(FreyaArena *arena,
                      const FreyaCompiledProgram *program,
                      size_t test_index, FreyaDiagList *diags, FILE *out,
                      FreyaVmOptions options) {
    FreyaVm vm;
    const FreyaCompiledTest *test;
    int status = 0;
    if (test_index >= program->test_count) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_RUNTIME_INVALID,
                       "no such test");
        return 1;
    }
    test = &program->tests[test_index];
    vm_init(&vm, arena, program, diags, out, options, NULL);
    /* Setup, test, and teardown share one VM so setup can seed the
       RNG or prepare files the test observes. A setup failure
       skips the test body; teardown always runs, and its failure
       fails the test even when the body passed. exit in any
       phase ends that phase only: the runner owns the process. */
    {
        const struct {
            int index;
            const char *phase;
            int only_if_passing;
        } phases[3] = {
            {test->setup_index, "SETUP", 0},
            {(int)test->function_index, "TEST", 1},
            {test->teardown_index, "TEARDOWN", 0},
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
                    /* exit(nonzero) carries no diagnostic. */
                    diags->current_file = test->file;
                    freya_diag_add(
                        arena, diags, freya_span_make(0, 0, 1, 1),
                            FREYA_DIAG_RUNTIME_FAILURE,
                        "%s exited with code %d", phases[phase].phase,
                        phase_status);
                    diags->current_file = NULL;
                }
            }
        }
    }
    return vm_finish(&vm, status, status != 0);
}

int freya_vm_call_function(FreyaArena *arena,
                           const FreyaCompiledProgram *program,
                           FreyaDiagList *diags, FILE *out,
                           FreyaVmOptions options, size_t function_index,
                           FreyaValue *args, size_t argc,
                           FreyaValue *result_out) {
    FreyaVm vm;
    int status;
    size_t i;
    *result_out = freya_value_void();
    if (function_index >= program->function_count) {
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_RUNTIME_INVALID,
                       "no such function");
        return 1;
    }
    vm_init(&vm, arena, program, diags, out, options, NULL);
    if (options.memory_cap_jump != NULL &&
        setjmp(*options.memory_cap_jump) != 0) {
        if (options.memory_cap_exceeded != NULL) {
            *options.memory_cap_exceeded = 1;
        }
        vm.cap_recovery = 1;
        /* The longjmp abandoned any sort handler frame; its
           guard entry no longer exists. */
        vm.sort_guard = NULL;
        while (vm.cap_root_count > 0) {
            freya_value_release(
                vm.cap_roots[--vm.cap_root_count]);
        }
        freya_vm_unwind(&vm);
        freya_value_release(vm.result);
        vm_finish(&vm, 1, 1);
        freya_runtime_reset_accounting();
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_RUNTIME_RESOURCE,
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
        freya_vm_unwind(&vm);
        status = vm.exited ? vm.exit_code : 1;
        freya_value_release(vm.result);
    } else {
        status = 0;
        *result_out = vm.stack_count > 0 ? freya_vm_pop(&vm)
                                         : vm.result;
        vm.result = freya_value_void();
    }
    {
        int finished = vm_finish(&vm, status, status != 0);
        if (finished != status && status == 0) {
            freya_value_release(*result_out);
            *result_out = freya_value_void();
        }
        return finished;
    }
}

int freya_vm_call_closure(FreyaArena *arena,
                          const FreyaCompiledProgram *program,
                          FreyaDiagList *diags, FILE *out,
                          FreyaVmOptions options, FreyaValue closure,
                          FreyaValue *result_out) {
    FreyaVm vm;
    int status;
    size_t index;
    *result_out = freya_value_void();
    if (closure.kind != FREYA_TYPE_FUNCTION) {
        freya_diag_add(arena, diags, freya_span_make(0, 0, 1, 1),
            FREYA_DIAG_RUNTIME_CONCURRENCY,
                       "thread entry is not a closure");
        return 1;
    }
    index = (size_t)closure.array->items[0].integer_value;
    vm_init(&vm, arena, program, diags, out, options, NULL);
    if (!freya_vm_enter_function(&vm, index, 0, &closure, (size_t)-1,
                                 NULL, freya_span_make(0, 0, 1, 1))) {
        /* Depth failure already recorded. */
    } else if (vm.frame_count > 0) {
        freya_vm_execute(&vm, 0);
    }
    if (vm.failed) {
        freya_vm_unwind(&vm);
        status = vm.exited ? vm.exit_code : 1;
        freya_value_release(vm.result);
    } else {
        status = 0;
        *result_out = vm.stack_count > 0 ? freya_vm_pop(&vm)
                                         : vm.result;
        vm.result = freya_value_void();
    }
    {
        int finished = vm_finish(&vm, status, status != 0);
        if (finished != status && status == 0) {
            freya_value_release(*result_out);
            *result_out = freya_value_void();
        }
        return finished;
    }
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
    /* This convenience entry is the unrestricted CLI surface;
       sandboxed callers use freya_vm_run_with_options with an
       explicit mask. */
    options.capabilities = FREYA_CAP_ALL;
    return freya_vm_run_with_options(arena, program, diags, out, options,
                                     NULL);
}
