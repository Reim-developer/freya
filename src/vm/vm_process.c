#include "vm/internal.h"

#include "core/utf8.h"
#include "freya/support.h"

#include <stdlib.h>
#include <string.h>

/* std/process Command dispatch: Freya value conversion and the
   capability gate at the VM edge; synchronous spawning,
   capture, timeout, and kill live in the shared engine
   (src/process/command.c), and the async forms live on the
   reactor (vm_reactor_process.c) behind the primitive
   futures in vm_process_async.c. The value conversion here
   is shared by both, so their Result values and error text
   cannot drift. Ownership:
   freya_vm_process_call consumes the args it is given. */

FreyaValue freya_vm_process_error_value(FreyaVm *vm,
                                        size_t enum_index,
                                        const char *message) {
    return freya_vm_result_value(
        vm, enum_index, 0,
        freya_value_string(message, strlen(message)));
}

/* NUL-terminated copy; embedded NUL bytes make it NULL, since
   an argv or environment entry with one is never valid. */
char *freya_vm_process_string_copy(FreyaValue value) {
    char *copy;
    if (memchr(value.string->data, '\0', value.string->length) !=
        NULL) {
        return NULL;
    }
    copy = (char *)malloc(value.string->length + 1);
    if (copy == NULL) return NULL;
    memcpy(copy, value.string->data, value.string->length);
    copy[value.string->length] = '\0';
    return copy;
}

int freya_vm_process_string_array_copy(FreyaValue value, char ***out,
                             size_t *count_out) {
    size_t i;
    *count_out = value.array->length;
    *out = (char **)calloc(*count_out == 0 ? 1 : *count_out,
                           sizeof **out);
    if (*out == NULL) return 0;
    for (i = 0; i < *count_out; i++) {
        (*out)[i] = freya_vm_process_string_copy(value.array->items[i]);
        if ((*out)[i] == NULL) return 0;
    }
    return 1;
}

void freya_vm_process_string_array_free(char **items, size_t count) {
    size_t i;
    if (items == NULL) return;
    for (i = 0; i < count; i++) {
        free(items[i]);
    }
    free(items);
}

FreyaValue freya_vm_process_output_value(FreyaVm *vm, size_t enum_index,
                               FreyaCommandOutput *output) {
    FreyaValue tuple;
    /* An interactive child's unread remainder is raw bytes:
       earlier pipe reads may have split a multi-byte
       sequence, so UTF-8 validation would reject output the
       caller already partly consumed. */
    if (!output->interactive &&
        (!freya_utf8_is_valid(output->stdout_data,
                              output->stdout_length) ||
         !freya_utf8_is_valid(output->stderr_data,
                              output->stderr_length))) {
        freya_command_output_free(output);
        return freya_vm_process_error_value(
            vm, enum_index,
            "process::command captured output is not valid UTF-8");
    }
    tuple = freya_value_tuple(5);
    tuple.tuple_fields[0] = freya_value_integer(output->status);
    tuple.tuple_fields[1] = freya_value_integer(output->signal);
    tuple.tuple_fields[2] = freya_value_string(output->stdout_data,
                                               output->stdout_length);
    tuple.tuple_fields[3] = freya_value_string(output->stderr_data,
                                               output->stderr_length);
    tuple.tuple_fields[4] = freya_value_boolean(output->timed_out);
    freya_command_output_free(output);
    return freya_vm_result_value(vm, enum_index, 1, tuple);
}

FreyaValue freya_vm_process_call(FreyaVm *vm, FreyaStdFn id,
                                 size_t argc, size_t enum_index,
                                 FreyaValue *args, FreyaSpan span) {
    FreyaValue result;
    size_t i;
    if (id == FREYA_STD_PROCESS_ID) {
        /* An async child has a negative handle; its id is
           the one read that works from any loop. */
        int64_t pid =
            freya_vm_reactor_process_is_async_handle(
                args[0].integer_value)
                ? freya_vm_reactor_process_id(
                      args[0].integer_value)
                : freya_command_id(args[0].integer_value);
        freya_value_release(args[0]);
        return freya_value_integer(pid);
    }
    if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                 "process::command")) {
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        return freya_value_void();
    }
    if (id == FREYA_STD_PROCESS_WAIT) {
        FreyaCommandOutput output;
        /* A synchronous wait on an async child pumps this
           VM's reactor until the child is collected; a
           synchronous child waits in the shared engine. */
        int ok =
            freya_vm_reactor_process_is_async_handle(
                args[0].integer_value)
                ? freya_vm_reactor_process_wait_sync(
                      vm, args[0].integer_value,
                      args[1].integer_value, &output)
                : freya_command_wait(args[0].integer_value,
                                     args[1].integer_value,
                                     &output);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (!ok) {
            result = freya_vm_process_error_value(vm, enum_index,
                                 output.error != NULL
                                     ? output.error
                                     : "process::command wait failed");
            freya_command_output_free(&output);
            return result;
        }
        return freya_vm_process_output_value(vm, enum_index, &output);
    }
    if (id == FREYA_STD_PROCESS_WRITE_STDIN) {
        char *error = NULL;
        int64_t written = 0;
        int ok;
        if (freya_vm_reactor_process_is_async_handle(
                args[0].integer_value)) {
            /* The synchronous pipe forms do not drive the
               reactor; the async child has its own. */
            for (i = 0; i < argc; i++) {
                freya_value_release(args[i]);
            }
            return freya_vm_process_error_value(
                vm, enum_index,
                "process::command child was spawned "
                "asynchronously; use write_stdin_asynchronous");
        }
        ok = freya_command_write_stdin(
            args[0].integer_value, args[1].string->data,
            args[1].string->length, args[2].integer_value, &written,
            &error);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_value_release(args[2]);
        if (!ok) {
            result = freya_vm_process_error_value(
                vm, enum_index,
                error != NULL ? error
                              : "process::command write stdin failed");
            free(error);
            return result;
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_integer(written));
    }
    if (id == FREYA_STD_PROCESS_READ_PIPE) {
        FreyaPipeRead pipe_read;
        int ok;
        if (freya_vm_reactor_process_is_async_handle(
                args[0].integer_value)) {
            for (i = 0; i < argc; i++) {
                freya_value_release(args[i]);
            }
            return freya_vm_process_error_value(
                vm, enum_index,
                "process::command child was spawned "
                "asynchronously; use read_stdout_asynchronous or "
                "read_stderr_asynchronous");
        }
        ok = freya_command_read_pipe(
            args[0].integer_value, (int)args[1].integer_value,
            args[2].integer_value, args[3].integer_value, &pipe_read);
        FreyaValue tuple;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_value_release(args[2]);
        freya_value_release(args[3]);
        if (!ok) {
            result = freya_vm_process_error_value(
                vm, enum_index,
                pipe_read.error != NULL
                    ? pipe_read.error
                    : "process::command read pipe failed");
            freya_command_pipe_read_free(&pipe_read);
            return result;
        }
        tuple = freya_value_tuple(3);
        tuple.tuple_fields[0] =
            freya_value_string(pipe_read.data, pipe_read.length);
        tuple.tuple_fields[1] = freya_value_boolean(pipe_read.eof);
        tuple.tuple_fields[2] =
            freya_value_boolean(pipe_read.timed_out);
        freya_command_pipe_read_free(&pipe_read);
        return freya_vm_result_value(vm, enum_index, 1, tuple);
    }
    if (id == FREYA_STD_PROCESS_CLOSE_STDIN) {
        char *error = NULL;
        int ok =
            freya_vm_reactor_process_is_async_handle(
                args[0].integer_value)
                ? freya_vm_reactor_process_close_stdin(
                      vm, args[0].integer_value, &error)
                : freya_command_close_stdin(
                      args[0].integer_value, &error);
        freya_value_release(args[0]);
        if (!ok) {
            result = freya_vm_process_error_value(
                vm, enum_index,
                error != NULL ? error
                              : "process::command close stdin failed");
            free(error);
            return result;
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_integer(0));
    }
    if (id == FREYA_STD_PROCESS_KILL) {
        char *error = NULL;
        int ok =
            freya_vm_reactor_process_is_async_handle(
                args[0].integer_value)
                ? freya_vm_reactor_process_kill(
                      vm, args[0].integer_value, &error)
                : freya_command_kill(args[0].integer_value,
                                     &error);
        freya_value_release(args[0]);
        if (!ok) {
            result = freya_vm_process_error_value(vm, enum_index,
                                 error != NULL ? error
                                               : "process::command kill failed");
            free(error);
            return result;
        }
        return freya_vm_result_value(vm, enum_index, 1,
                                     freya_value_integer(0));
    }
    /* Spawn and synchronous command share the spec shape; the
       synchronous form adds timeout_ms and capture. */
    {
        FreyaCommandSpec spec;
        char **argv = NULL;
        char **env = NULL;
        char **env_remove = NULL;
        char *cwd = NULL;
        int valid;
        memset(&spec, 0, sizeof spec);
        valid = freya_vm_process_string_array_copy(args[0], &argv, &spec.argc) &&
                freya_vm_process_string_array_copy(args[3], &env, &spec.env_count) &&
                freya_vm_process_string_array_copy(args[4], &env_remove,
                                  &spec.env_remove_count);
        cwd = freya_vm_process_string_copy(args[6]);
        valid = valid && cwd != NULL;
        if (!valid) {
            result = freya_vm_process_error_value(
                vm, enum_index,
                "process::command argument contains a NUL byte");
        } else {
            spec.argv = (const char *const *)argv;
            spec.stdin_data = args[1].string->data;
            spec.stdin_length = args[1].string->length;
            spec.stdin_piped = args[2].boolean_value;
            spec.env = (const char *const *)env;
            spec.env_remove = (const char *const *)env_remove;
            spec.env_clear = args[5].boolean_value;
            spec.cwd = cwd;
            spec.capture = 1;
            spec.interactive =
                id == FREYA_STD_PROCESS_SPAWN_PIPED;
            if (id == FREYA_STD_PROCESS_COMMAND) {
                FreyaCommandOutput output;
                int ok;
                spec.timeout_ms = args[7].integer_value;
                spec.capture = args[8].boolean_value;
                ok = freya_command_run(&spec, &output);
                if (!ok) {
                    result = freya_vm_process_error_value(
                        vm, enum_index,
                        output.error != NULL
                            ? output.error
                            : "process::command failed");
                    freya_command_output_free(&output);
                } else {
                    result = freya_vm_process_output_value(vm, enum_index, &output);
                }
            } else {
                int64_t handle = 0;
                char *error = NULL;
                if (freya_command_spawn(&spec, &handle, &error)) {
                    result = freya_vm_result_value(
                        vm, enum_index, 1, freya_value_integer(handle));
                } else {
                    result = freya_vm_process_error_value(
                        vm, enum_index,
                        error != NULL ? error
                                      : "process::command spawn failed");
                    free(error);
                }
            }
        }
        freya_vm_process_string_array_free(argv, spec.argc);
        freya_vm_process_string_array_free(env, spec.env_count);
        freya_vm_process_string_array_free(env_remove, spec.env_remove_count);
        free(cwd);
    }
    for (i = 0; i < argc; i++) {
        freya_value_release(args[i]);
    }
    return result;
}
