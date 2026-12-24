#if defined(_WIN32)

#include "process/command_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Windows spawn ---- */

/* Quotes one argument for a CreateProcess command line using
   the standard backslash rules CommandLineToArgvW parses. */
static int append_quoted(Capture *line, const char *argument) {
    size_t i;
    size_t backslashes = 0;
    int quote = argument[0] == '\0';
    for (i = 0; argument[i] != '\0'; i++) {
        if (argument[i] == ' ' || argument[i] == '\t' ||
            argument[i] == '"') {
            quote = 1;
        }
    }
    if (!quote) {
        return freya_cmd_capture_append(line, argument, strlen(argument));
    }
    if (!freya_cmd_capture_append(line, "\"", 1)) return 0;
    for (i = 0; argument[i] != '\0'; i++) {
        if (argument[i] == '\\') {
            backslashes++;
            continue;
        }
        if (argument[i] == '"') {
            size_t k;
            for (k = 0; k < backslashes * 2 + 1; k++) {
                if (!freya_cmd_capture_append(line, "\\", 1)) return 0;
            }
            if (!freya_cmd_capture_append(line, "\"", 1)) return 0;
        } else {
            size_t k;
            for (k = 0; k < backslashes; k++) {
                if (!freya_cmd_capture_append(line, "\\", 1)) return 0;
            }
            if (!freya_cmd_capture_append(line, argument + i, 1)) return 0;
        }
        backslashes = 0;
    }
    {
        size_t k;
        for (k = 0; k < backslashes * 2; k++) {
            if (!freya_cmd_capture_append(line, "\\", 1)) return 0;
        }
    }
    return freya_cmd_capture_append(line, "\"", 1);
}

/* Resolves argv[0] against the effective PATH, so an
   overridden PATH governs the search exactly as on POSIX.
   The .exe form wins over the bare name: Git for Windows
   ships an extensionless shell script beside git.exe, and
   CreateProcess on the script fails with access denied. */
static char *resolve_program(const char *program, const EnvList *env) {
    const char *path;
    const char *cursor;
    int has_separator = strchr(program, '/') != NULL ||
                        strchr(program, '\\') != NULL;
    int has_extension = strchr(program, '.') != NULL;
    if (has_separator) {
        return freya_cmd_duplicate_text(program);
    }
    path = freya_cmd_env_list_get(env, "PATH");
    if (path == NULL) path = "";
    cursor = path;
    for (;;) {
        const char *semi = strchr(cursor, ';');
        size_t dir_length =
            semi == NULL ? strlen(cursor) : (size_t)(semi - cursor);
        int suffix;
        for (suffix = 0; suffix < 2; suffix++) {
            const char *tail =
                has_extension ? "" : suffix == 0 ? ".exe" : "";
            size_t total;
            char *candidate;
            DWORD attributes;
            if (suffix == 1 && has_extension) break;
            total = dir_length + 1 + strlen(program) + strlen(tail) + 1;
            candidate = (char *)malloc(total);
            if (candidate == NULL) return NULL;
            if (dir_length == 0) {
                snprintf(candidate, total, "%s%s", program, tail);
            } else {
                snprintf(candidate, total, "%.*s\\%s%s",
                         (int)dir_length, cursor, program, tail);
            }
            attributes = GetFileAttributesA(candidate);
            if (attributes != INVALID_FILE_ATTRIBUTES &&
                (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                return candidate;
            }
            free(candidate);
        }
        if (semi == NULL) break;
        cursor = semi + 1;
    }
    return NULL;
}

typedef struct {
    HANDLE pipe;
    Capture *capture;
    Child *child;
} ReaderArgs;

static DWORD WINAPI reader_main(void *parameter) {
    ReaderArgs *args = (ReaderArgs *)parameter;
    char buffer[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(args->pipe, buffer, (DWORD)sizeof buffer, &got,
                      NULL) ||
            got == 0) {
            break;
        }
        if (!freya_cmd_capture_append(args->capture, buffer, got)) {
            TerminateProcess(args->child->process, 125);
            break;
        }
    }
    return 0;
}

typedef struct {
    HANDLE pipe;
    const char *data;
    size_t length;
} WriterArgs;

/* Feeds stdin on its own thread: a synchronous WriteFile on
   the waiting thread blocks while the pipe buffer is full,
   so a child that never reads a large stdin would defeat
   the timeout. The writer owns and closes the pipe. */
static DWORD WINAPI writer_main(void *parameter) {
    WriterArgs *args = (WriterArgs *)parameter;
    size_t sent = 0;
    while (sent < args->length) {
        DWORD written = 0;
        size_t remaining = args->length - sent;
        DWORD chunk = remaining > 65536 ? 65536 : (DWORD)remaining;
        if (!WriteFile(args->pipe, args->data + sent, chunk,
                       &written, NULL) ||
            written == 0) {
            break;
        }
        sent += written;
    }
    CloseHandle(args->pipe);
    return 0;
}

int freya_cmd_windows_spawn(const FreyaCommandSpec *spec,
                               Child *child, char **error_out) {
    EnvList env;
    char *program = NULL;
    Capture line;
    char *env_block = NULL;
    SECURITY_ATTRIBUTES security;
    HANDLE stdin_read = NULL;
    HANDLE stdout_write = NULL;
    HANDLE stderr_write = NULL;
    HANDLE devnull = NULL;
    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    size_t i;
    int ok = 0;
    memset(&line, 0, sizeof line);
    memset(&startup, 0, sizeof startup);
    memset(&process, 0, sizeof process);
    if (!freya_cmd_env_build(spec, &env)) {
        *error_out = freya_cmd_duplicate_text(
            "process::command environment entry must be NAME=value");
        return 0;
    }
    program = resolve_program(spec->argv[0], &env);
    if (program == NULL) {
        *error_out = freya_cmd_error_format(spec->argv[0],
                                  "program not found in PATH");
        goto done;
    }
    for (i = 0; i < spec->argc; i++) {
        const char *argument = i == 0 ? program : spec->argv[i];
        if (i > 0 && !freya_cmd_capture_append(&line, " ", 1)) goto oom;
        if (!append_quoted(&line, argument)) goto oom;
    }
    {
        size_t total = 1;
        size_t at = 0;
        for (i = 0; i < env.count; i++) {
            total += strlen(env.items[i]) + 1;
        }
        env_block = (char *)malloc(total + 1);
        if (env_block == NULL) goto oom;
        for (i = 0; i < env.count; i++) {
            size_t length = strlen(env.items[i]) + 1;
            memcpy(env_block + at, env.items[i], length);
            at += length;
        }
        env_block[at] = '\0';
    }
    security.nLength = sizeof security;
    security.lpSecurityDescriptor = NULL;
    security.bInheritHandle = TRUE;
    if (spec->stdin_piped &&
        !CreatePipe(&stdin_read, &child->stdin_write, &security, 0)) {
        *error_out = freya_cmd_os_error_text("process::command pipe");
        goto done;
    }
    if (spec->capture &&
        (!CreatePipe(&child->stdout_read, &stdout_write, &security,
                     0) ||
         !CreatePipe(&child->stderr_read, &stderr_write, &security,
                     0))) {
        *error_out = freya_cmd_os_error_text("process::command pipe");
        goto done;
    }
    if (child->stdin_write != NULL) {
        SetHandleInformation(child->stdin_write, HANDLE_FLAG_INHERIT,
                             0);
    }
    if (child->stdout_read != NULL) {
        SetHandleInformation(child->stdout_read, HANDLE_FLAG_INHERIT,
                             0);
    }
    if (child->stderr_read != NULL) {
        SetHandleInformation(child->stderr_read, HANDLE_FLAG_INHERIT,
                             0);
    }
    devnull = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          &security, OPEN_EXISTING, 0, NULL);
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = spec->stdin_piped ? stdin_read : devnull;
    startup.hStdOutput =
        spec->capture ? stdout_write : GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError =
        spec->capture ? stderr_write : GetStdHandle(STD_ERROR_HANDLE);
    if (!CreateProcessA(program, line.data, NULL, NULL, TRUE, 0,
                        env_block,
                        spec->cwd != NULL && spec->cwd[0] != '\0'
                            ? spec->cwd
                            : NULL,
                        &startup, &process)) {
        *error_out = freya_cmd_os_error_text(spec->argv[0]);
        goto done;
    }
    child->process = process.hProcess;
    child->pid = (int64_t)process.dwProcessId;
    CloseHandle(process.hThread);
    ok = 1;
    goto done;
oom:
    *error_out = freya_cmd_duplicate_text("out of memory");
done:
    if (stdin_read != NULL) CloseHandle(stdin_read);
    if (stdout_write != NULL) CloseHandle(stdout_write);
    if (stderr_write != NULL) CloseHandle(stderr_write);
    if (devnull != NULL && devnull != INVALID_HANDLE_VALUE) {
        CloseHandle(devnull);
    }
    free(line.data);
    free(env_block);
    free(program);
    freya_cmd_env_list_free(&env);
    return ok;
}

void freya_cmd_windows_kill(Child *child) {
    if (!child->reaped && child->process != NULL) {
        TerminateProcess(child->process, 125);
    }
}

/* Reader threads drain the capture pipes and a writer
   thread feeds stdin while this thread watches the
   deadline, so no stream can deadlock the others or defeat
   the timeout. */
int freya_cmd_windows_wait(Child *child, int64_t timeout_ms) {
    ReaderArgs out_args;
    ReaderArgs err_args;
    WriterArgs in_args;
    int64_t deadline =
        timeout_ms > 0 ? freya_cmd_monotonic_ms() + timeout_ms : 0;
    out_args.pipe = child->stdout_read;
    out_args.capture = &child->out;
    out_args.child = child;
    err_args.pipe = child->stderr_read;
    err_args.capture = &child->err;
    err_args.child = child;
    in_args.pipe = child->stdin_write;
    in_args.data = child->stdin_data;
    in_args.length = child->stdin_length;
    if (child->capture) {
        child->out_thread =
            CreateThread(NULL, 0, reader_main, &out_args, 0, NULL);
        child->err_thread =
            CreateThread(NULL, 0, reader_main, &err_args, 0, NULL);
        if (child->out_thread == NULL || child->err_thread == NULL) {
            child->out.overflow = 1;
            freya_cmd_windows_kill(child);
        }
    }
    if (child->stdin_write != NULL) {
        child->in_thread =
            CreateThread(NULL, 0, writer_main, &in_args, 0, NULL);
        if (child->in_thread == NULL) {
            CloseHandle(child->stdin_write);
            child->stdin_write = NULL;
        }
    }
    for (;;) {
        DWORD wait = WaitForSingleObject(child->process, 10);
        if (wait == WAIT_OBJECT_0) break;
        if (deadline > 0 && !child->timed_out &&
            freya_cmd_monotonic_ms() >= deadline) {
            child->timed_out = 1;
            freya_cmd_windows_kill(child);
        }
    }
    if (child->in_thread != NULL) {
        /* The child is gone; a grandchild may still hold the
           read end, so cancel a writer blocked on a full
           pipe instead of joining it forever. The writer
           closes the pipe on every path. */
        if (WaitForSingleObject(child->in_thread, 0) !=
            WAIT_OBJECT_0) {
            CancelSynchronousIo(child->in_thread);
        }
        WaitForSingleObject(child->in_thread, INFINITE);
        CloseHandle(child->in_thread);
        child->in_thread = NULL;
        child->stdin_write = NULL;
    }
    {
        DWORD code = 0;
        GetExitCodeProcess(child->process, &code);
        child->reaped = 1;
        child->status = child->timed_out ? -1 : (int)code;
        child->signal = 0;
    }
    if (child->out_thread != NULL) {
        WaitForSingleObject(child->out_thread, INFINITE);
        CloseHandle(child->out_thread);
        child->out_thread = NULL;
    }
    if (child->err_thread != NULL) {
        WaitForSingleObject(child->err_thread, INFINITE);
        CloseHandle(child->err_thread);
        child->err_thread = NULL;
    }
    return !child->out.overflow && !child->err.overflow;
}

#else

/* The POSIX engine is command_posix.c; this translation
   unit is empty there. */
typedef int freya_cmd_windows_unused;

#endif
