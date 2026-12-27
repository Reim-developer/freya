#define _POSIX_C_SOURCE 200809L

#include "vm/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "freya/support.h"

/* Async child processes: output_async, status_async,
 * spawn_async, spawn_piped_async, wait_async,
 * write_stdin_async, and the read pipe forms on the libuv
 * reactor (vm_reactor_process.c owns uv_spawn, uv_pipe,
 * capture buffers, and exit state; this file owns the
 * primitive futures and the Result semantics).
 *
 * The operation is a primitive future; its first poll
 * starts it, exactly as async TCP does, so calling an
 * async form never spawns before it is awaited or spawned
 * as a task. A command form spawns and then waits on the
 * same operation; a spawn form completes with the running
 * child handle; a wait, read, or write form starts one
 * operation on a child an async spawn returned. The
 * synchronous Result contract is unchanged: the same
 * Output and PipeRead values, the same error text, the
 * same deadlines, built through the shared conversion in
 * vm_process.c.
 *
 * Cancellation is delivered by the scheduler poll, never
 * inside a libuv callback, and a readiness callback racing
 * cancellation only enqueues the future, so exactly one of
 * completion and cancellation wins. Cancelling a wait,
 * read, or write leaves the child running and usable, as
 * cancelling a TCP read leaves the stream usable;
 * cancelling a command form kills and discards its child,
 * because nobody else can collect it, and the future fails
 * cancelled at once while the exit callback reaps the
 * child in the background. A write chunk still in flight
 * at cancellation or at its deadline keeps delivering
 * under libuv ownership and is not recalled, so the
 * unconfirmed remainder must not be rewritten.
 *
 * The state is tracked by the operation itself: VM destroy
 * detaches it through the operation detach callback while
 * the heap is whole, and teardown is exactly once on
 * completion, cancellation, or detach.
 */

enum {
    SLOT_PRIMITIVE = FREYA_FUT_SLOT_PRIMITIVE,
    SLOT_AUX = FREYA_FUT_SLOT_AUX,
    SLOT_ENUM_INDEX = 9
};

typedef struct ProcState ProcState;
struct ProcState {
    FreyaVm *vm;
    FreyaValue future; /* not owned; the operation retains
                          it while pending */
    int primitive;
    size_t enum_index;
    FreyaProcOp *op;
};

static void proc_state_teardown(ProcState *state) {
    state->future.array->items[SLOT_AUX] = freya_value_void();
    if (state->op != NULL) {
        FreyaProcOp *op = state->op;
        state->op = NULL;
        freya_vm_reactor_process_op_finish(op);
    }
    free(state);
}

static int proc_complete(ProcState *state, FreyaValue result) {
    FreyaVm *vm = state->vm;
    FreyaValue future = state->future;
    proc_state_teardown(state);
    freya_vm_future_complete(vm, future, result);
    return 1;
}

static int proc_complete_failure(ProcState *state,
                                 const char *message) {
    return proc_complete(
        state, freya_vm_process_error_value(
                   state->vm, state->enum_index, message));
}

static int proc_complete_success(ProcState *state,
                                 FreyaValue payload) {
    return proc_complete(
        state, freya_vm_result_value(state->vm,
                                     state->enum_index, 1,
                                     payload));
}

/* Detach at VM destroy: tear down without completing the
   future, while the heap is whole. The operation teardown
   that follows in the reactor releases the future. */
static void proc_state_detach(void *argument) {
    ProcState *state = (ProcState *)argument;
    state->future.array->items[SLOT_AUX] = freya_value_void();
    state->op = NULL;
    free(state);
}

void freya_vm_process_async_cancel(FreyaVm *vm,
                                   FreyaValue future) {
    FreyaValue aux = future.array->items[SLOT_AUX];
    if (aux.kind == FREYA_TYPE_PTR) {
        ProcState *state =
            (ProcState *)freya_value_as_ptr(aux);
        future.array->items[SLOT_AUX] = freya_value_void();
        if (state->op != NULL) {
            FreyaProcOp *op = state->op;
            state->op = NULL;
            /* Only the command form owns its child; the
               other forms leave it running and usable. */
            freya_vm_reactor_process_op_cancel(
                op, state->primitive ==
                        FREYA_PRIM_PROCESS_COMMAND);
        }
        free(state);
    } else {
        /* Never polled: nothing spawned, nothing to tear
           down beyond the packed arguments. */
        future.array->items[SLOT_AUX] = freya_value_void();
        freya_value_release(aux);
    }
    freya_vm_future_fail(vm, future, "task cancelled", 1);
}

/* Starts the operation from the argument array the
   dispatch packed, replacing it in the aux slot. Returns
   NULL with the operation already completed, or the state
   to poll. Validation order matches the synchronous
   forms: pipe argument checks before the child claim, the
   stdin-closed check inside it. */
static ProcState *proc_state_create(FreyaVm *vm,
                                    FreyaValue future,
                                    FreyaValue aux) {
    ProcState *state =
        (ProcState *)freya_xrealloc(NULL, sizeof *state);
    int primitive =
        (int)future.array->items[SLOT_PRIMITIVE].integer_value;
    memset(state, 0, sizeof *state);
    state->vm = vm;
    state->future = future;
    state->primitive = primitive;
    state->enum_index =
        (size_t)future.array->items[SLOT_ENUM_INDEX].integer_value;
    future.array->items[SLOT_AUX] = freya_value_ptr(state);

    if (primitive == FREYA_PRIM_PROCESS_COMMAND ||
        primitive == FREYA_PRIM_PROCESS_SPAWN ||
        primitive == FREYA_PRIM_PROCESS_SPAWN_PIPED) {
        FreyaCommandSpec spec;
        char **argv = NULL;
        char **env = NULL;
        char **env_remove = NULL;
        char *cwd = NULL;
        char *error = NULL;
        int64_t handle = 0;
        int valid;
        memset(&spec, 0, sizeof spec);
        valid = freya_vm_process_string_array_copy(
                    aux.array->items[0], &argv, &spec.argc) &&
                freya_vm_process_string_array_copy(
                    aux.array->items[3], &env, &spec.env_count) &&
                freya_vm_process_string_array_copy(
                    aux.array->items[4], &env_remove,
                    &spec.env_remove_count);
        cwd = freya_vm_process_string_copy(aux.array->items[6]);
        valid = valid && cwd != NULL;
        if (!valid) {
            freya_vm_process_string_array_free(argv, spec.argc);
            freya_vm_process_string_array_free(env,
                                               spec.env_count);
            freya_vm_process_string_array_free(
                env_remove, spec.env_remove_count);
            free(cwd);
            freya_value_release(aux);
            proc_complete_failure(
                state,
                "process::command argument contains a NUL "
                "byte");
            return NULL;
        }
        spec.argv = (const char *const *)argv;
        spec.stdin_data = aux.array->items[1].string->data;
        spec.stdin_length = aux.array->items[1].string->length;
        spec.stdin_piped = aux.array->items[2].boolean_value;
        spec.env = (const char *const *)env;
        spec.env_remove = (const char *const *)env_remove;
        spec.env_clear = aux.array->items[5].boolean_value;
        spec.cwd = cwd;
        spec.capture = 1;
        spec.interactive =
            primitive == FREYA_PRIM_PROCESS_SPAWN_PIPED;
        if (primitive == FREYA_PRIM_PROCESS_COMMAND) {
            spec.timeout_ms = aux.array->items[7].integer_value;
            spec.capture = aux.array->items[8].boolean_value;
        }
        if (!freya_vm_reactor_process_spawn(vm, &spec, &handle,
                                            &error)) {
            freya_vm_process_string_array_free(argv, spec.argc);
            freya_vm_process_string_array_free(env,
                                               spec.env_count);
            freya_vm_process_string_array_free(
                env_remove, spec.env_remove_count);
            free(cwd);
            freya_value_release(aux);
            proc_complete_failure(
                state, error != NULL
                           ? error
                           : "process::command spawn failed");
            free(error);
            return NULL;
        }
        freya_vm_process_string_array_free(argv, spec.argc);
        freya_vm_process_string_array_free(env, spec.env_count);
        freya_vm_process_string_array_free(env_remove,
                                           spec.env_remove_count);
        free(cwd);
        if (primitive != FREYA_PRIM_PROCESS_COMMAND) {
            freya_value_release(aux);
            proc_complete_success(state,
                                  freya_value_integer(handle));
            return NULL;
        }
        state->op = freya_vm_reactor_process_wait_start(
            vm, future, handle, spec.timeout_ms, state,
            proc_state_detach, &error);
        freya_value_release(aux);
        if (state->op == NULL) {
            /* The child spawned but the wait could not
               start: kill and discard it rather than leak a
               child nobody can name. The wait claim failed
               only on a timer, so kill through the handle. */
            freya_vm_reactor_process_discard(vm, handle);
            proc_complete_failure(
                state, error != NULL
                           ? error
                           : "process::command wait failed");
            free(error);
            return NULL;
        }
        return state;
    }

    /* Wait, write, and read operate on a child an async
       spawn returned; a synchronous child has no reactor
       handles to wait on. */
    {
        int64_t handle = aux.array->items[0].integer_value;
        char *error = NULL;
        if (!freya_vm_reactor_process_is_async_handle(handle)) {
            freya_value_release(aux);
            proc_complete_failure(
                state,
                "process::command asynchronous operation needs a "
                "child from spawn_asynchronous or "
                "spawn_piped_asynchronous");
            return NULL;
        }
        if (primitive == FREYA_PRIM_PROCESS_WAIT) {
            state->op = freya_vm_reactor_process_wait_start(
                vm, future, handle,
                aux.array->items[1].integer_value, state,
                proc_state_detach, &error);
        } else if (primitive ==
                   FREYA_PRIM_PROCESS_WRITE_STDIN) {
            int64_t timeout_ms =
                aux.array->items[2].integer_value;
            if (timeout_ms <= 0) {
                freya_value_release(aux);
                proc_complete_failure(
                    state,
                    "process::command write_stdin timeout_ms "
                    "must be positive");
                return NULL;
            }
            state->op = freya_vm_reactor_process_write_start(
                vm, future, handle,
                aux.array->items[1].string->data,
                aux.array->items[1].string->length, timeout_ms,
                state, proc_state_detach, &error);
        } else {
            int64_t stream = aux.array->items[1].integer_value;
            int64_t max_bytes =
                aux.array->items[2].integer_value;
            int64_t timeout_ms =
                aux.array->items[3].integer_value;
            const char *problem = NULL;
            if (stream != 0 && stream != 1) {
                problem =
                    "process::command pipe stream must be 0 "
                    "or 1";
            } else if (max_bytes <= 0) {
                problem = "process::command read max_bytes "
                          "must be positive";
            } else if (timeout_ms <= 0) {
                problem = "process::command read timeout_ms "
                          "must be positive";
            }
            if (problem != NULL) {
                freya_value_release(aux);
                proc_complete_failure(state, problem);
                return NULL;
            }
            state->op = freya_vm_reactor_process_read_start(
                vm, future, handle, (int)stream, max_bytes,
                timeout_ms, state, proc_state_detach, &error);
        }
        freya_value_release(aux);
        if (state->op == NULL) {
            proc_complete_failure(
                state, error != NULL
                           ? error
                           : "process::command operation failed");
            free(error);
            return NULL;
        }
        return state;
    }
}

int freya_vm_process_async_poll(FreyaVm *vm, FreyaValue future,
                                FreyaSpan span) {
    FreyaValue aux = future.array->items[SLOT_AUX];
    ProcState *state;
    FreyaCommandOutput output;
    FreyaPipeRead pipe_read;
    int64_t written = 0;
    char *error = NULL;
    int outcome;
    (void)span;
    if (aux.kind == FREYA_TYPE_ARRAY) {
        state = proc_state_create(vm, future, aux);
        if (state == NULL) {
            return 1;
        }
    } else {
        state = (ProcState *)freya_value_as_ptr(aux);
    }
    outcome = freya_vm_reactor_process_op_poll(
        state->op, &output, &pipe_read, &written, &error);
    if (outcome < 0) {
        return 0;
    }
    if (outcome == 0) {
        /* A wait failure still carries the collected output
           buffers; a read or write failure carries none. */
        if (state->primitive == FREYA_PRIM_PROCESS_COMMAND ||
            state->primitive == FREYA_PRIM_PROCESS_WAIT) {
            freya_command_output_free(&output);
        }
        proc_complete_failure(
            state, error != NULL
                       ? error
                       : "process::command operation failed");
        free(error);
        return 1;
    }
    if (state->primitive == FREYA_PRIM_PROCESS_COMMAND ||
        state->primitive == FREYA_PRIM_PROCESS_WAIT) {
        FreyaValue result = freya_vm_process_output_value(
            vm, state->enum_index, &output);
        return proc_complete(state, result);
    }
    if (state->primitive == FREYA_PRIM_PROCESS_READ_PIPE) {
        FreyaValue tuple = freya_value_tuple(3);
        tuple.tuple_fields[0] =
            freya_value_string(pipe_read.data, pipe_read.length);
        tuple.tuple_fields[1] =
            freya_value_boolean(pipe_read.eof);
        tuple.tuple_fields[2] =
            freya_value_boolean(pipe_read.timed_out);
        freya_command_pipe_read_free(&pipe_read);
        return proc_complete_success(state, tuple);
    }
    return proc_complete_success(state,
                                 freya_value_integer(written));
}
