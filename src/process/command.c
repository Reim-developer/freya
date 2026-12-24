#define _POSIX_C_SOURCE 200809L

#include "process/command_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
/* windows.h and its feature macros come from
   command_internal.h. */
#else
#include <pthread.h>
#include <signal.h>
#include <unistd.h>
extern char **environ;
#endif

/* Child process engine behind std/process Command, shared by
   the VM and generated C++ programs so both surfaces spawn,
   capture, time out, and kill identically.

   A child is a small integer handle into a process table, like
   TCP sockets: a stale handle is an error, never a crash, and
   distinct handles may be waited on concurrently from several
   threads. The table lock is never held across a blocking wait.

   Capture is bounded: each stream keeps at most 64 MiB, the
   same limit fs::read applies to a file; a child that writes
   past it is killed and the wait reports an error instead of
   growing without bound.

   Split by responsibility (see command_internal.h):
     command.c         capture, environment, child table,
                       and the public surface
     command_posix.c   POSIX spawn, pipe driving, reap
     command_windows.c Windows spawn, reader/writer threads,
                       wait */

int freya_cmd_capture_append(Capture *capture, const char *data,
                          size_t length) {
    if (capture->length + length > FREYA_CAPTURE_LIMIT) {
        capture->overflow = 1;
        return 0;
    }
    if (capture->length + length + 1 > capture->capacity) {
        size_t capacity = capture->capacity == 0 ? 8192
                                                 : capture->capacity;
        char *grown;
        while (capacity < capture->length + length + 1) {
            capacity *= 2;
        }
        grown = (char *)realloc(capture->data, capacity);
        if (grown == NULL) {
            capture->overflow = 1;
            return 0;
        }
        capture->data = grown;
        capture->capacity = capacity;
    }
    memcpy(capture->data + capture->length, data, length);
    capture->length += length;
    capture->data[capture->length] = '\0';
    return 1;
}

char *freya_cmd_capture_take(Capture *capture, size_t max_bytes,
                             size_t *length_out) {
    size_t take = capture->length < max_bytes ? capture->length
                                              : max_bytes;
    char *data = freya_cmd_duplicate_range(
        capture->data != NULL ? capture->data : "", take);
    if (data == NULL) {
        return NULL;
    }
    if (take < capture->length) {
        memmove(capture->data, capture->data + take,
                capture->length - take);
    }
    capture->length -= take;
    if (capture->data != NULL) {
        capture->data[capture->length] = '\0';
    }
    *length_out = take;
    return data;
}

void freya_cmd_buffer_lock(Child *child) {
#if defined(_WIN32)
    AcquireSRWLockExclusive(&child->buffer_lock);
#else
    (void)child;
#endif
}

void freya_cmd_buffer_unlock(Child *child) {
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&child->buffer_lock);
#else
    (void)child;
#endif
}

char *freya_cmd_duplicate_range(const char *text, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

char *freya_cmd_duplicate_text(const char *text) {
    return freya_cmd_duplicate_range(text, strlen(text));
}

char *freya_cmd_error_format(const char *what, const char *detail) {
    size_t length = strlen(what) + 2 + strlen(detail) + 1;
    char *message = (char *)malloc(length);
    if (message == NULL) {
        return freya_cmd_duplicate_text(what);
    }
    snprintf(message, length, "%s: %s", what, detail);
    return message;
}

#if defined(_WIN32)
char *freya_cmd_os_error_code_text(const char *what, DWORD code) {
    char buffer[256];
    DWORD written = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, code, 0, buffer, (DWORD)sizeof buffer, NULL);
    if (written == 0) {
        snprintf(buffer, sizeof buffer, "error %lu",
                 (unsigned long)code);
    } else {
        while (written > 0 &&
               (buffer[written - 1] == '\n' ||
                buffer[written - 1] == '\r')) {
            buffer[--written] = '\0';
        }
    }
    return freya_cmd_error_format(what, buffer);
}

char *freya_cmd_os_error_text(const char *what) {
    return freya_cmd_os_error_code_text(what, GetLastError());
}
#else
char *freya_cmd_os_error_text(const char *what) {
    return freya_cmd_error_format(what, strerror(errno));
}
#endif

/* ---- Environment assembly ---- */

/* One owned "NAME=value" list: the inherited environment (unless
   cleared) with removals dropped and overrides applied, last
   override winning. Names compare case-insensitively on
   Windows, exactly elsewhere. */
static int env_name_equal(const char *left, size_t left_length,
                          const char *right, size_t right_length) {
    size_t i;
    if (left_length != right_length) {
        return 0;
    }
    for (i = 0; i < left_length; i++) {
#if defined(_WIN32)
        char a = left[i];
        char b = right[i];
        if (a >= 'a' && a <= 'z') a = (char)(a - 'a' + 'A');
        if (b >= 'a' && b <= 'z') b = (char)(b - 'a' + 'A');
        if (a != b) return 0;
#else
        if (left[i] != right[i]) return 0;
#endif
    }
    return 1;
}

static size_t env_name_length(const char *entry) {
    const char *equal = strchr(entry, '=');
    return equal == NULL ? strlen(entry)
                         : (size_t)(equal - entry);
}

int freya_cmd_env_list_set(EnvList *list, const char *entry) {
    size_t name_length = env_name_length(entry);
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (env_name_equal(list->items[i],
                           env_name_length(list->items[i]), entry,
                           name_length)) {
            char *copy = freya_cmd_duplicate_text(entry);
            if (copy == NULL) return 0;
            free(list->items[i]);
            list->items[i] = copy;
            return 1;
        }
    }
    if (list->count == list->capacity) {
        size_t capacity = list->capacity == 0 ? 32 : list->capacity * 2;
        char **grown =
            (char **)realloc(list->items, capacity * sizeof *grown);
        if (grown == NULL) return 0;
        list->items = grown;
        list->capacity = capacity;
    }
    list->items[list->count] = freya_cmd_duplicate_text(entry);
    if (list->items[list->count] == NULL) return 0;
    list->count++;
    return 1;
}

void freya_cmd_env_list_remove(EnvList *list, const char *name) {
    size_t i = 0;
    while (i < list->count) {
        if (env_name_equal(list->items[i],
                           env_name_length(list->items[i]), name,
                           strlen(name))) {
            free(list->items[i]);
            list->count--;
            list->items[i] = list->items[list->count];
        } else {
            i++;
        }
    }
}

void freya_cmd_env_list_free(EnvList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        free(list->items[i]);
    }
    free(list->items);
    memset(list, 0, sizeof *list);
}

const char *freya_cmd_env_list_get(const EnvList *list,
                                const char *name) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (env_name_equal(list->items[i],
                           env_name_length(list->items[i]), name,
                           strlen(name))) {
            const char *equal = strchr(list->items[i], '=');
            return equal == NULL ? "" : equal + 1;
        }
    }
    return NULL;
}

/* Builds the effective environment. Returns 0 on allocation
   failure or a malformed override (no '=' or an empty name). */
int freya_cmd_env_build(const FreyaCommandSpec *spec, EnvList *out) {
    size_t i;
    memset(out, 0, sizeof *out);
    if (!spec->env_clear) {
#if defined(_WIN32)
        char *block = GetEnvironmentStringsA();
        const char *cursor = block;
        if (block == NULL) return 0;
        while (*cursor != '\0') {
            /* Skip the per-drive "=C:=..." pseudo entries. */
            if (cursor[0] != '=' && !freya_cmd_env_list_set(out, cursor)) {
                FreeEnvironmentStringsA(block);
                freya_cmd_env_list_free(out);
                return 0;
            }
            cursor += strlen(cursor) + 1;
        }
        FreeEnvironmentStringsA(block);
#else
        if (environ != NULL) {
            for (i = 0; environ[i] != NULL; i++) {
                if (!freya_cmd_env_list_set(out, environ[i])) {
                    freya_cmd_env_list_free(out);
                    return 0;
                }
            }
        }
#endif
    }
    for (i = 0; i < spec->env_remove_count; i++) {
        freya_cmd_env_list_remove(out, spec->env_remove[i]);
    }
    for (i = 0; i < spec->env_count; i++) {
        const char *entry = spec->env[i];
        if (strchr(entry, '=') == NULL || entry[0] == '=') {
            freya_cmd_env_list_free(out);
            return 0;
        }
        if (!freya_cmd_env_list_set(out, entry)) {
            freya_cmd_env_list_free(out);
            return 0;
        }
    }
    return 1;
}

/* ---- Child table ---- */

Child freya_cmd_children[FREYA_CHILD_TABLE_SIZE];
#if defined(_WIN32)
static SRWLOCK children_lock = SRWLOCK_INIT;
void freya_cmd_children_lock_acquire(void) {
    AcquireSRWLockExclusive(&children_lock);
}
void freya_cmd_children_lock_release(void) {
    ReleaseSRWLockExclusive(&children_lock);
}
#else
static pthread_mutex_t children_lock = PTHREAD_MUTEX_INITIALIZER;
void freya_cmd_children_lock_acquire(void) {
    pthread_mutex_lock(&children_lock);
}
void freya_cmd_children_lock_release(void) {
    pthread_mutex_unlock(&children_lock);
}
#endif

/* Handles encode a generation beside the table slot, so a
   stale copy naming a waited-on child cannot alias the next
   child that reuses the slot. */
Child *freya_cmd_child_claim(int64_t handle) {
    Child *child;
    if (handle < 1) {
        return NULL;
    }
    freya_cmd_children_lock_acquire();
    child = &freya_cmd_children[(handle - 1) % FREYA_CHILD_TABLE_SIZE];
    if (!child->used ||
        child->generation != (handle - 1) / FREYA_CHILD_TABLE_SIZE) {
        freya_cmd_children_lock_release();
        return NULL;
    }
    return child; /* lock held; caller releases */
}

int64_t freya_cmd_monotonic_ms(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

void freya_command_output_free(FreyaCommandOutput *output) {
    if (output == NULL) return;
    free(output->stdout_data);
    free(output->stderr_data);
    free(output->error);
    memset(output, 0, sizeof *output);
}



/* ---- Public surface ---- */

static void child_reset(Child *child) {
    int64_t generation = child->generation + 1;
#if defined(_WIN32)
    /* Threads first: a reader still appending to a capture
       must be stopped before the captures are freed below.
       Wait joins them on the normal path; this covers
       spawn-failure and abandoned children. */
    {
        HANDLE threads[3] = {child->in_thread, child->out_thread,
                             child->err_thread};
        size_t i;
        for (i = 0; i < 3; i++) {
            if (threads[i] != NULL) {
                if (WaitForSingleObject(threads[i], 0) !=
                    WAIT_OBJECT_0) {
                    CancelSynchronousIo(threads[i]);
                }
                WaitForSingleObject(threads[i], INFINITE);
                CloseHandle(threads[i]);
            }
        }
    }
    if (child->process != NULL) CloseHandle(child->process);
    if (child->stdin_write != NULL) CloseHandle(child->stdin_write);
    if (child->stdout_read != NULL) CloseHandle(child->stdout_read);
    if (child->stderr_read != NULL) CloseHandle(child->stderr_read);
#else
    if (child->stdin_fd >= 0) close(child->stdin_fd);
    if (child->stdout_fd >= 0) close(child->stdout_fd);
    if (child->stderr_fd >= 0) close(child->stderr_fd);
#endif
    free(child->stdin_data);
    free(child->out.data);
    free(child->err.data);
#if defined(_WIN32)
    free(child->out_args);
    free(child->err_args);
#endif
    memset(child, 0, sizeof *child);
    child->generation = generation;
#if !defined(_WIN32)
    child->stdin_fd = -1;
    child->stdout_fd = -1;
    child->stderr_fd = -1;
#endif
}

int freya_command_spawn(const FreyaCommandSpec *given,
                        int64_t *handle_out, char **error_out) {
    /* An interactive child always has all three pipes and no
       preset stdin: normalize here so every caller (VM,
       generated C++) spawns the same shape. */
    FreyaCommandSpec normalized = *given;
    const FreyaCommandSpec *spec = &normalized;
    size_t i;
    if (normalized.interactive) {
        normalized.stdin_piped = 1;
        normalized.capture = 1;
        normalized.stdin_data = NULL;
        normalized.stdin_length = 0;
    }
    *error_out = NULL;
    if (spec->argc == 0 || spec->argv[0][0] == '\0') {
        *error_out = freya_cmd_duplicate_text("process::command program is empty");
        return 0;
    }
#if !defined(_WIN32)
    /* Feeding stdin to a child that already exited must be
       an EPIPE error, never a signal that kills the parent. */
    signal(SIGPIPE, SIG_IGN);
#endif
    freya_cmd_children_lock_acquire();
    for (i = 0; i < FREYA_CHILD_TABLE_SIZE; i++) {
        if (!freya_cmd_children[i].used) break;
    }
    if (i == FREYA_CHILD_TABLE_SIZE) {
        freya_cmd_children_lock_release();
        *error_out = freya_cmd_duplicate_text(
            "process::command too many live freya_cmd_children");
        return 0;
    }
    {
        Child *child = &freya_cmd_children[i];
        int64_t generation = child->generation;
        memset(child, 0, sizeof *child);
        child->generation = generation;
#if !defined(_WIN32)
        child->stdin_fd = -1;
        child->stdout_fd = -1;
        child->stderr_fd = -1;
#endif
        child->used = 1;
        child->capture = spec->capture;
        child->interactive = spec->interactive;
        if (spec->stdin_piped && spec->stdin_length > 0) {
            child->stdin_data =
                freya_cmd_duplicate_range(spec->stdin_data, spec->stdin_length);
            if (child->stdin_data == NULL) {
                child->used = 0;
                freya_cmd_children_lock_release();
                *error_out = freya_cmd_duplicate_text("out of memory");
                return 0;
            }
            child->stdin_length = spec->stdin_length;
        }
        *handle_out =
            child->generation * FREYA_CHILD_TABLE_SIZE + (int64_t)i + 1;
    }
    freya_cmd_children_lock_release();
    {
        Child *child = freya_cmd_child_claim(*handle_out);
        int spawned;
        if (child == NULL) {
            *error_out = freya_cmd_duplicate_text("process::command spawn failed");
            return 0;
        }
        freya_cmd_children_lock_release();
#if defined(_WIN32)
        spawned = freya_cmd_windows_spawn(spec, child, error_out);
#else
        spawned = freya_cmd_posix_spawn(spec, child, error_out);
#endif
        if (!spawned) {
            freya_cmd_children_lock_acquire();
            child_reset(child);
            freya_cmd_children_lock_release();
            return 0;
        }
    }
    return 1;
}

int freya_command_wait(int64_t handle, int64_t timeout_ms,
                       FreyaCommandOutput *output) {
    Child *child;
    int ok;
    memset(output, 0, sizeof *output);
    child = freya_cmd_child_claim(handle);
    if (child == NULL || child->waiting || child->pipe_busy) {
        if (child != NULL) freya_cmd_children_lock_release();
        output->error = freya_cmd_duplicate_text(
            child != NULL && child->pipe_busy
                ? "process::command pipe operation in progress"
                : "process::command child already waited on");
        return 0;
    }
    child->waiting = 1;
    freya_cmd_children_lock_release();
#if defined(_WIN32)
    ok = freya_cmd_windows_wait(child, timeout_ms);
#else
    ok = freya_cmd_posix_wait(child, timeout_ms);
#endif
    output->status = child->status;
    output->signal = child->signal;
    output->timed_out = child->timed_out;
    output->interactive = child->interactive;
    output->stdout_data = child->out.data;
    output->stdout_length = child->out.length;
    output->stderr_data = child->err.data;
    output->stderr_length = child->err.length;
    child->out.data = NULL;
    child->err.data = NULL;
    freya_cmd_children_lock_acquire();
    child_reset(child);
    freya_cmd_children_lock_release();
    if (!ok) {
        output->error = freya_cmd_duplicate_text(
            "process::command captured output exceeds the 64 MiB "
            "limit");
        return 0;
    }
    if (output->stdout_data == NULL) {
        output->stdout_data = freya_cmd_duplicate_text("");
    }
    if (output->stderr_data == NULL) {
        output->stderr_data = freya_cmd_duplicate_text("");
    }
    return 1;
}

int freya_command_kill(int64_t handle, char **error_out) {
    Child *child;
    *error_out = NULL;
    child = freya_cmd_child_claim(handle);
    if (child == NULL) {
        *error_out =
            freya_cmd_duplicate_text("process::command child already waited on");
        return 0;
    }
    freya_cmd_children_lock_release();
#if defined(_WIN32)
    freya_cmd_windows_kill(child);
#else
    freya_cmd_posix_kill(child);
#endif
    return 1;
}

int64_t freya_command_id(int64_t handle) {
    Child *child = freya_cmd_child_claim(handle);
    int64_t pid;
    if (child == NULL) return 0;
    pid = child->pid;
    freya_cmd_children_lock_release();
    return pid;
}

void freya_command_pipe_read_free(FreyaPipeRead *read_out) {
    if (read_out == NULL) return;
    free(read_out->data);
    free(read_out->error);
    memset(read_out, 0, sizeof *read_out);
}

/* Claims the child for one pipe operation: interactive only,
   not waiting, not already busy. The table lock is released
   before the operation; pipe_busy keeps wait and a second
   pipe operation out until pipe_release. NULL with a malloc'd
   error otherwise. */
static Child *pipe_claim(int64_t handle, char **error_out) {
    Child *child = freya_cmd_child_claim(handle);
    const char *problem = NULL;
    if (child == NULL) {
        problem = "process::command child already waited on";
    } else if (!child->interactive) {
        problem = "process::command child has no interactive "
                  "pipes; use spawn_piped";
    } else if (child->waiting) {
        problem = "process::command child already waited on";
    } else if (child->pipe_busy) {
        problem = "process::command pipe operation in progress";
    }
    if (problem != NULL) {
        if (child != NULL) freya_cmd_children_lock_release();
        *error_out = freya_cmd_duplicate_text(problem);
        return NULL;
    }
    child->pipe_busy = 1;
    freya_cmd_children_lock_release();
    return child;
}

static void pipe_release(Child *child) {
    freya_cmd_children_lock_acquire();
    child->pipe_busy = 0;
    freya_cmd_children_lock_release();
}

int freya_command_write_stdin(int64_t handle, const char *data,
                              size_t length, int64_t timeout_ms,
                              int64_t *written_out,
                              char **error_out) {
    Child *child;
    int ok;
    *error_out = NULL;
    *written_out = 0;
    if (timeout_ms <= 0) {
        *error_out = freya_cmd_duplicate_text(
            "process::command write_stdin timeout_ms must be "
            "positive");
        return 0;
    }
    child = pipe_claim(handle, error_out);
    if (child == NULL) return 0;
    if (child->stdin_closed) {
        pipe_release(child);
        *error_out = freya_cmd_duplicate_text(
            "process::command stdin is closed");
        return 0;
    }
#if defined(_WIN32)
    ok = freya_cmd_windows_write_stdin(child, data, length,
                                       timeout_ms, written_out,
                                       error_out);
#else
    ok = freya_cmd_posix_write_stdin(child, data, length,
                                     timeout_ms, written_out,
                                     error_out);
#endif
    pipe_release(child);
    return ok;
}

int freya_command_read_pipe(int64_t handle, int stream,
                            int64_t max_bytes, int64_t timeout_ms,
                            FreyaPipeRead *read_out) {
    Child *child;
    int ok;
    memset(read_out, 0, sizeof *read_out);
    if (stream != 0 && stream != 1) {
        read_out->error = freya_cmd_duplicate_text(
            "process::command pipe stream must be 0 or 1");
        return 0;
    }
    if (max_bytes <= 0) {
        read_out->error = freya_cmd_duplicate_text(
            "process::command read max_bytes must be positive");
        return 0;
    }
    if (timeout_ms <= 0) {
        read_out->error = freya_cmd_duplicate_text(
            "process::command read timeout_ms must be positive");
        return 0;
    }
    child = pipe_claim(handle, &read_out->error);
    if (child == NULL) return 0;
#if defined(_WIN32)
    ok = freya_cmd_windows_read_pipe(child, stream, max_bytes,
                                     timeout_ms, read_out);
#else
    ok = freya_cmd_posix_read_pipe(child, stream, max_bytes,
                                   timeout_ms, read_out);
#endif
    pipe_release(child);
    if (ok && read_out->data == NULL) {
        read_out->data = freya_cmd_duplicate_text("");
    }
    return ok;
}

int freya_command_close_stdin(int64_t handle, char **error_out) {
    Child *child;
    *error_out = NULL;
    child = pipe_claim(handle, error_out);
    if (child == NULL) return 0;
    if (!child->stdin_closed) {
#if defined(_WIN32)
        freya_cmd_windows_close_stdin(child);
#else
        freya_cmd_posix_close_stdin(child);
#endif
        child->stdin_closed = 1;
    }
    pipe_release(child);
    return 1;
}

int freya_command_run(const FreyaCommandSpec *spec,
                      FreyaCommandOutput *output) {
    int64_t handle;
    char *error = NULL;
    memset(output, 0, sizeof *output);
    if (!freya_command_spawn(spec, &handle, &error)) {
        output->error = error;
        return 0;
    }
    return freya_command_wait(handle, spec->timeout_ms, output);
}
