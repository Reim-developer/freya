#define _POSIX_C_SOURCE 200809L

#include "freya/cpp_support.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0600
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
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
   growing without bound. */

#define FREYA_CHILD_TABLE_SIZE 64
#define FREYA_CAPTURE_LIMIT (64u * 1024u * 1024u)

typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    int overflow;
} Capture;

static int capture_append(Capture *capture, const char *data,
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

static char *duplicate_range(const char *text, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static char *duplicate_text(const char *text) {
    return duplicate_range(text, strlen(text));
}

static char *error_format(const char *what, const char *detail) {
    size_t length = strlen(what) + 2 + strlen(detail) + 1;
    char *message = (char *)malloc(length);
    if (message == NULL) {
        return duplicate_text(what);
    }
    snprintf(message, length, "%s: %s", what, detail);
    return message;
}

#if defined(_WIN32)
static char *os_error_text(const char *what) {
    DWORD code = GetLastError();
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
    return error_format(what, buffer);
}
#else
static char *os_error_text(const char *what) {
    return error_format(what, strerror(errno));
}
#endif

/* ---- Environment assembly ---- */

/* One owned "NAME=value" list: the inherited environment (unless
   cleared) with removals dropped and overrides applied, last
   override winning. Names compare case-insensitively on
   Windows, exactly elsewhere. */
typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} EnvList;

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

static int env_list_set(EnvList *list, const char *entry) {
    size_t name_length = env_name_length(entry);
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (env_name_equal(list->items[i],
                           env_name_length(list->items[i]), entry,
                           name_length)) {
            char *copy = duplicate_text(entry);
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
    list->items[list->count] = duplicate_text(entry);
    if (list->items[list->count] == NULL) return 0;
    list->count++;
    return 1;
}

static void env_list_remove(EnvList *list, const char *name) {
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

static void env_list_free(EnvList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        free(list->items[i]);
    }
    free(list->items);
    memset(list, 0, sizeof *list);
}

static const char *env_list_get(const EnvList *list,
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
static int env_build(const FreyaCommandSpec *spec, EnvList *out) {
    size_t i;
    memset(out, 0, sizeof *out);
    if (!spec->env_clear) {
#if defined(_WIN32)
        char *block = GetEnvironmentStringsA();
        const char *cursor = block;
        if (block == NULL) return 0;
        while (*cursor != '\0') {
            /* Skip the per-drive "=C:=..." pseudo entries. */
            if (cursor[0] != '=' && !env_list_set(out, cursor)) {
                FreeEnvironmentStringsA(block);
                env_list_free(out);
                return 0;
            }
            cursor += strlen(cursor) + 1;
        }
        FreeEnvironmentStringsA(block);
#else
        if (environ != NULL) {
            for (i = 0; environ[i] != NULL; i++) {
                if (!env_list_set(out, environ[i])) {
                    env_list_free(out);
                    return 0;
                }
            }
        }
#endif
    }
    for (i = 0; i < spec->env_remove_count; i++) {
        env_list_remove(out, spec->env_remove[i]);
    }
    for (i = 0; i < spec->env_count; i++) {
        const char *entry = spec->env[i];
        if (strchr(entry, '=') == NULL || entry[0] == '=') {
            env_list_free(out);
            return 0;
        }
        if (!env_list_set(out, entry)) {
            env_list_free(out);
            return 0;
        }
    }
    return 1;
}

/* ---- Child table ---- */

typedef struct Child {
    int used;
    int waiting;
    int64_t generation;
    int64_t pid;
    int capture;
    char *stdin_data;
    size_t stdin_length;
    size_t stdin_sent;
    Capture out;
    Capture err;
    int status;
    int signal;
    int reaped;
    int timed_out;
#if defined(_WIN32)
    HANDLE process;
    HANDLE stdin_write;
    HANDLE stdout_read;
    HANDLE stderr_read;
    HANDLE out_thread;
    HANDLE err_thread;
    HANDLE in_thread;
#else
    int stdin_fd;
    int stdout_fd;
    int stderr_fd;
#endif
} Child;

static Child children[FREYA_CHILD_TABLE_SIZE];
#if defined(_WIN32)
static SRWLOCK children_lock = SRWLOCK_INIT;
static void children_lock_acquire(void) {
    AcquireSRWLockExclusive(&children_lock);
}
static void children_lock_release(void) {
    ReleaseSRWLockExclusive(&children_lock);
}
#else
static pthread_mutex_t children_lock = PTHREAD_MUTEX_INITIALIZER;
static void children_lock_acquire(void) {
    pthread_mutex_lock(&children_lock);
}
static void children_lock_release(void) {
    pthread_mutex_unlock(&children_lock);
}
#endif

/* Handles encode a generation beside the table slot, so a
   stale copy naming a waited-on child cannot alias the next
   child that reuses the slot. */
static Child *child_claim(int64_t handle) {
    Child *child;
    if (handle < 1) {
        return NULL;
    }
    children_lock_acquire();
    child = &children[(handle - 1) % FREYA_CHILD_TABLE_SIZE];
    if (!child->used ||
        child->generation != (handle - 1) / FREYA_CHILD_TABLE_SIZE) {
        children_lock_release();
        return NULL;
    }
    return child; /* lock held; caller releases */
}

static int64_t monotonic_ms(void) {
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

#if !defined(_WIN32)
/* ---- POSIX spawn ---- */

static int set_cloexec(int fd) {
    int flags = fcntl(fd, F_GETFD);
    return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

static int set_nonblock(int fd) {
    int flags = fcntl(fd, F_GETFL);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

/* Resolves argv[0] against the effective PATH, as Rust's
   Command does when the caller overrides PATH. A name with a
   slash is used as given. Returns an owned path or NULL. */
static char *resolve_program(const char *program, const EnvList *env) {
    const char *path;
    const char *cursor;
    if (strchr(program, '/') != NULL) {
        return duplicate_text(program);
    }
    path = env_list_get(env, "PATH");
    if (path == NULL) {
        path = "/usr/local/bin:/usr/bin:/bin";
    }
    cursor = path;
    for (;;) {
        const char *colon = strchr(cursor, ':');
        size_t dir_length =
            colon == NULL ? strlen(cursor) : (size_t)(colon - cursor);
        size_t total = dir_length + 1 + strlen(program) + 1;
        char *candidate = (char *)malloc(total);
        if (candidate == NULL) return NULL;
        if (dir_length == 0) {
            snprintf(candidate, total, "./%s", program);
        } else {
            snprintf(candidate, total, "%.*s/%s", (int)dir_length,
                     cursor, program);
        }
        if (access(candidate, X_OK) == 0) {
            return candidate;
        }
        free(candidate);
        if (colon == NULL) break;
        cursor = colon + 1;
    }
    return NULL;
}

static int posix_spawn_child(const FreyaCommandSpec *spec, Child *child,
                             char **error_out) {
    EnvList env;
    char *program = NULL;
    char **argv = NULL;
    char **envp = NULL;
    int stdin_pipe[2] = {-1, -1};
    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    int error_pipe[2] = {-1, -1};
    pid_t pid;
    size_t i;
    int ok = 0;

    if (!env_build(spec, &env)) {
        *error_out = duplicate_text(
            "process::command environment entry must be NAME=value");
        return 0;
    }
    program = resolve_program(spec->argv[0], &env);
    if (program == NULL) {
        *error_out = error_format(spec->argv[0],
                                  "program not found in PATH");
        goto done;
    }
    argv = (char **)calloc(spec->argc + 1, sizeof *argv);
    envp = (char **)calloc(env.count + 1, sizeof *envp);
    if (argv == NULL || envp == NULL) {
        *error_out = duplicate_text("out of memory");
        goto done;
    }
    argv[0] = program;
    for (i = 1; i < spec->argc; i++) {
        argv[i] = (char *)spec->argv[i];
    }
    for (i = 0; i < env.count; i++) {
        envp[i] = env.items[i];
    }
    if ((spec->stdin_piped && pipe(stdin_pipe) != 0) ||
        (spec->capture && pipe(stdout_pipe) != 0) ||
        (spec->capture && pipe(stderr_pipe) != 0) ||
        pipe(error_pipe) != 0) {
        *error_out = os_error_text("process::command pipe");
        goto done;
    }
    if (!set_cloexec(error_pipe[1])) {
        *error_out = os_error_text("process::command pipe");
        goto done;
    }
    pid = fork();
    if (pid < 0) {
        *error_out = os_error_text("process::command fork");
        goto done;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (spec->cwd != NULL && spec->cwd[0] != '\0' &&
            chdir(spec->cwd) != 0) {
            int saved = errno;
            ssize_t ignored = write(error_pipe[1], &saved, sizeof saved);
            (void)ignored;
            _exit(127);
        }
        if (spec->stdin_piped) {
            dup2(stdin_pipe[0], STDIN_FILENO);
        } else if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
        }
        if (spec->capture) {
            dup2(stdout_pipe[1], STDOUT_FILENO);
            dup2(stderr_pipe[1], STDERR_FILENO);
        }
        /* Close every pipe end above the standard streams. */
        {
            int fds[8] = {stdin_pipe[0], stdin_pipe[1], stdout_pipe[0],
                          stdout_pipe[1], stderr_pipe[0],
                          stderr_pipe[1], error_pipe[0], devnull};
            for (i = 0; i < 8; i++) {
                if (fds[i] > STDERR_FILENO) close(fds[i]);
            }
        }
        execve(program, argv, envp);
        {
            int saved = errno;
            ssize_t ignored = write(error_pipe[1], &saved, sizeof saved);
            (void)ignored;
        }
        _exit(127);
    }
    child->pid = (int64_t)pid;
    close(error_pipe[1]);
    error_pipe[1] = -1;
    {
        int child_errno = 0;
        ssize_t got = read(error_pipe[0], &child_errno,
                           sizeof child_errno);
        if (got == (ssize_t)sizeof child_errno) {
            int status;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
            }
            errno = child_errno;
            *error_out = os_error_text(spec->argv[0]);
            goto done;
        }
    }
    if (spec->stdin_piped) {
        close(stdin_pipe[0]);
        stdin_pipe[0] = -1;
        child->stdin_fd = stdin_pipe[1];
        stdin_pipe[1] = -1;
        set_nonblock(child->stdin_fd);
    }
    if (spec->capture) {
        close(stdout_pipe[1]);
        stdout_pipe[1] = -1;
        close(stderr_pipe[1]);
        stderr_pipe[1] = -1;
        child->stdout_fd = stdout_pipe[0];
        stdout_pipe[0] = -1;
        child->stderr_fd = stderr_pipe[0];
        stderr_pipe[0] = -1;
        set_nonblock(child->stdout_fd);
        set_nonblock(child->stderr_fd);
    }
    ok = 1;
done:
    {
        int fds[8] = {stdin_pipe[0], stdin_pipe[1], stdout_pipe[0],
                      stdout_pipe[1], stderr_pipe[0], stderr_pipe[1],
                      error_pipe[0], error_pipe[1]};
        for (i = 0; i < 8; i++) {
            if (fds[i] >= 0) close(fds[i]);
        }
    }
    free(argv);
    free(envp);
    free(program);
    env_list_free(&env);
    return ok;
}

static void posix_reap(Child *child, int block) {
    int status;
    pid_t got;
    if (child->reaped) return;
    do {
        got = waitpid((pid_t)child->pid, &status,
                      block ? 0 : WNOHANG);
    } while (got < 0 && errno == EINTR);
    if (got == (pid_t)child->pid) {
        child->reaped = 1;
        if (WIFEXITED(status)) {
            child->status = WEXITSTATUS(status);
            child->signal = 0;
        } else if (WIFSIGNALED(status)) {
            child->status = -1;
            child->signal = WTERMSIG(status);
        }
    }
}

static void posix_kill(Child *child) {
    if (!child->reaped && child->pid > 0) {
        kill((pid_t)child->pid, SIGKILL);
    }
}

/* Drives stdin/stdout/stderr until the child exits and both
   captured streams reach EOF, or the deadline passes (kill,
   timed_out). Returns 0 only on capture overflow. */
static int posix_wait(Child *child, int64_t timeout_ms) {
    int64_t deadline =
        timeout_ms > 0 ? monotonic_ms() + timeout_ms : 0;
    for (;;) {
        struct pollfd fds[3];
        int count = 0;
        int stdin_index = -1;
        int stdout_index = -1;
        int stderr_index = -1;
        int poll_timeout = 20;
        int ready;
        if (child->stdin_fd >= 0) {
            if (child->stdin_sent >= child->stdin_length) {
                close(child->stdin_fd);
                child->stdin_fd = -1;
            } else {
                stdin_index = count;
                fds[count].fd = child->stdin_fd;
                fds[count].events = POLLOUT;
                fds[count].revents = 0;
                count++;
            }
        }
        if (child->stdout_fd >= 0) {
            stdout_index = count;
            fds[count].fd = child->stdout_fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            count++;
        }
        if (child->stderr_fd >= 0) {
            stderr_index = count;
            fds[count].fd = child->stderr_fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            count++;
        }
        posix_reap(child, 0);
        if (child->reaped && child->stdout_fd < 0 &&
            child->stderr_fd < 0) {
            if (child->stdin_fd >= 0) {
                close(child->stdin_fd);
                child->stdin_fd = -1;
            }
            return !child->out.overflow && !child->err.overflow;
        }
        if (deadline > 0 && !child->timed_out &&
            monotonic_ms() >= deadline) {
            child->timed_out = 1;
            posix_kill(child);
        }
        if (count == 0) {
            /* Nothing to poll (inherited streams): wait. */
            if (deadline > 0 && !child->timed_out) {
                int64_t remaining = deadline - monotonic_ms();
                if (remaining > 0) {
                    struct timespec pause;
                    pause.tv_sec = 0;
                    pause.tv_nsec = (remaining < 20 ? remaining : 20) *
                                    1000000;
                    nanosleep(&pause, NULL);
                    continue;
                }
            }
            posix_reap(child, 1);
            continue;
        }
        ready = poll(fds, (nfds_t)count, poll_timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (stdin_index >= 0 && fds[stdin_index].revents != 0) {
            ssize_t sent = write(
                child->stdin_fd,
                child->stdin_data + child->stdin_sent,
                child->stdin_length - child->stdin_sent);
            if (sent > 0) {
                child->stdin_sent += (size_t)sent;
            } else if (sent < 0 && errno != EAGAIN &&
                       errno != EINTR) {
                close(child->stdin_fd);
                child->stdin_fd = -1;
            }
        }
        if (stdout_index >= 0 && fds[stdout_index].revents != 0) {
            char buffer[65536];
            ssize_t got = read(child->stdout_fd, buffer, sizeof buffer);
            if (got > 0) {
                if (!capture_append(&child->out, buffer, (size_t)got)) {
                    posix_kill(child);
                }
            } else if (got == 0 ||
                       (got < 0 && errno != EAGAIN && errno != EINTR)) {
                close(child->stdout_fd);
                child->stdout_fd = -1;
            }
        }
        if (stderr_index >= 0 && fds[stderr_index].revents != 0) {
            char buffer[65536];
            ssize_t got = read(child->stderr_fd, buffer, sizeof buffer);
            if (got > 0) {
                if (!capture_append(&child->err, buffer, (size_t)got)) {
                    posix_kill(child);
                }
            } else if (got == 0 ||
                       (got < 0 && errno != EAGAIN && errno != EINTR)) {
                close(child->stderr_fd);
                child->stderr_fd = -1;
            }
        }
    }
    posix_reap(child, 1);
    return !child->out.overflow && !child->err.overflow;
}
#endif /* POSIX */

#if defined(_WIN32)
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
        return capture_append(line, argument, strlen(argument));
    }
    if (!capture_append(line, "\"", 1)) return 0;
    for (i = 0; argument[i] != '\0'; i++) {
        if (argument[i] == '\\') {
            backslashes++;
            continue;
        }
        if (argument[i] == '"') {
            size_t k;
            for (k = 0; k < backslashes * 2 + 1; k++) {
                if (!capture_append(line, "\\", 1)) return 0;
            }
            if (!capture_append(line, "\"", 1)) return 0;
        } else {
            size_t k;
            for (k = 0; k < backslashes; k++) {
                if (!capture_append(line, "\\", 1)) return 0;
            }
            if (!capture_append(line, argument + i, 1)) return 0;
        }
        backslashes = 0;
    }
    {
        size_t k;
        for (k = 0; k < backslashes * 2; k++) {
            if (!capture_append(line, "\\", 1)) return 0;
        }
    }
    return capture_append(line, "\"", 1);
}

/* Resolves argv[0] against the effective PATH (with the .exe
   suffix CreateProcess would append), so an overridden PATH
   governs the search exactly as on POSIX. */
static char *resolve_program(const char *program, const EnvList *env) {
    const char *path;
    const char *cursor;
    int has_separator = strchr(program, '/') != NULL ||
                        strchr(program, '\\') != NULL;
    int has_extension = strchr(program, '.') != NULL;
    if (has_separator) {
        return duplicate_text(program);
    }
    path = env_list_get(env, "PATH");
    if (path == NULL) path = "";
    cursor = path;
    for (;;) {
        const char *semi = strchr(cursor, ';');
        size_t dir_length =
            semi == NULL ? strlen(cursor) : (size_t)(semi - cursor);
        int suffix;
        for (suffix = 0; suffix < 2; suffix++) {
            const char *tail = suffix == 0 ? "" : ".exe";
            size_t total;
            char *candidate;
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
            if (GetFileAttributesA(candidate) !=
                INVALID_FILE_ATTRIBUTES) {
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
        if (!capture_append(args->capture, buffer, got)) {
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

static int windows_spawn_child(const FreyaCommandSpec *spec,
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
    if (!env_build(spec, &env)) {
        *error_out = duplicate_text(
            "process::command environment entry must be NAME=value");
        return 0;
    }
    program = resolve_program(spec->argv[0], &env);
    if (program == NULL) {
        *error_out = error_format(spec->argv[0],
                                  "program not found in PATH");
        goto done;
    }
    for (i = 0; i < spec->argc; i++) {
        const char *argument = i == 0 ? program : spec->argv[i];
        if (i > 0 && !capture_append(&line, " ", 1)) goto oom;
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
        *error_out = os_error_text("process::command pipe");
        goto done;
    }
    if (spec->capture &&
        (!CreatePipe(&child->stdout_read, &stdout_write, &security,
                     0) ||
         !CreatePipe(&child->stderr_read, &stderr_write, &security,
                     0))) {
        *error_out = os_error_text("process::command pipe");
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
        *error_out = os_error_text(spec->argv[0]);
        goto done;
    }
    child->process = process.hProcess;
    child->pid = (int64_t)process.dwProcessId;
    CloseHandle(process.hThread);
    ok = 1;
    goto done;
oom:
    *error_out = duplicate_text("out of memory");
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
    env_list_free(&env);
    return ok;
}

static void windows_kill(Child *child) {
    if (!child->reaped && child->process != NULL) {
        TerminateProcess(child->process, 125);
    }
}

/* Reader threads drain the capture pipes and a writer
   thread feeds stdin while this thread watches the
   deadline, so no stream can deadlock the others or defeat
   the timeout. */
static int windows_wait(Child *child, int64_t timeout_ms) {
    ReaderArgs out_args;
    ReaderArgs err_args;
    WriterArgs in_args;
    int64_t deadline =
        timeout_ms > 0 ? monotonic_ms() + timeout_ms : 0;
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
            windows_kill(child);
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
            monotonic_ms() >= deadline) {
            child->timed_out = 1;
            windows_kill(child);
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
#endif /* Windows */

/* ---- Public surface ---- */

static void child_reset(Child *child) {
    int64_t generation = child->generation + 1;
    free(child->stdin_data);
    free(child->out.data);
    free(child->err.data);
#if defined(_WIN32)
    if (child->process != NULL) CloseHandle(child->process);
    if (child->stdin_write != NULL) CloseHandle(child->stdin_write);
    if (child->stdout_read != NULL) CloseHandle(child->stdout_read);
    if (child->stderr_read != NULL) CloseHandle(child->stderr_read);
    if (child->in_thread != NULL) CloseHandle(child->in_thread);
    if (child->out_thread != NULL) CloseHandle(child->out_thread);
    if (child->err_thread != NULL) CloseHandle(child->err_thread);
#else
    if (child->stdin_fd >= 0) close(child->stdin_fd);
    if (child->stdout_fd >= 0) close(child->stdout_fd);
    if (child->stderr_fd >= 0) close(child->stderr_fd);
#endif
    memset(child, 0, sizeof *child);
    child->generation = generation;
#if !defined(_WIN32)
    child->stdin_fd = -1;
    child->stdout_fd = -1;
    child->stderr_fd = -1;
#endif
}

int freya_command_spawn(const FreyaCommandSpec *spec,
                        int64_t *handle_out, char **error_out) {
    size_t i;
    *error_out = NULL;
    if (spec->argc == 0 || spec->argv[0][0] == '\0') {
        *error_out = duplicate_text("process::command program is empty");
        return 0;
    }
#if !defined(_WIN32)
    /* Feeding stdin to a child that already exited must be
       an EPIPE error, never a signal that kills the parent. */
    signal(SIGPIPE, SIG_IGN);
#endif
    children_lock_acquire();
    for (i = 0; i < FREYA_CHILD_TABLE_SIZE; i++) {
        if (!children[i].used) break;
    }
    if (i == FREYA_CHILD_TABLE_SIZE) {
        children_lock_release();
        *error_out = duplicate_text(
            "process::command too many live children");
        return 0;
    }
    {
        Child *child = &children[i];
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
        if (spec->stdin_piped && spec->stdin_length > 0) {
            child->stdin_data =
                duplicate_range(spec->stdin_data, spec->stdin_length);
            if (child->stdin_data == NULL) {
                child->used = 0;
                children_lock_release();
                *error_out = duplicate_text("out of memory");
                return 0;
            }
            child->stdin_length = spec->stdin_length;
        }
        *handle_out =
            child->generation * FREYA_CHILD_TABLE_SIZE + (int64_t)i + 1;
    }
    children_lock_release();
    {
        Child *child = child_claim(*handle_out);
        int spawned;
        if (child == NULL) {
            *error_out = duplicate_text("process::command spawn failed");
            return 0;
        }
        children_lock_release();
#if defined(_WIN32)
        spawned = windows_spawn_child(spec, child, error_out);
#else
        spawned = posix_spawn_child(spec, child, error_out);
#endif
        if (!spawned) {
            children_lock_acquire();
            child_reset(child);
            children_lock_release();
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
    child = child_claim(handle);
    if (child == NULL || child->waiting) {
        if (child != NULL) children_lock_release();
        output->error =
            duplicate_text("process::command child already waited on");
        return 0;
    }
    child->waiting = 1;
    children_lock_release();
#if defined(_WIN32)
    ok = windows_wait(child, timeout_ms);
#else
    ok = posix_wait(child, timeout_ms);
#endif
    output->status = child->status;
    output->signal = child->signal;
    output->timed_out = child->timed_out;
    output->stdout_data = child->out.data;
    output->stdout_length = child->out.length;
    output->stderr_data = child->err.data;
    output->stderr_length = child->err.length;
    child->out.data = NULL;
    child->err.data = NULL;
    children_lock_acquire();
    child_reset(child);
    children_lock_release();
    if (!ok) {
        output->error = duplicate_text(
            "process::command captured output exceeds the 64 MiB "
            "limit");
        return 0;
    }
    if (output->stdout_data == NULL) {
        output->stdout_data = duplicate_text("");
    }
    if (output->stderr_data == NULL) {
        output->stderr_data = duplicate_text("");
    }
    return 1;
}

int freya_command_kill(int64_t handle, char **error_out) {
    Child *child;
    *error_out = NULL;
    child = child_claim(handle);
    if (child == NULL) {
        *error_out =
            duplicate_text("process::command child already waited on");
        return 0;
    }
    children_lock_release();
#if defined(_WIN32)
    windows_kill(child);
#else
    posix_kill(child);
#endif
    return 1;
}

int64_t freya_command_id(int64_t handle) {
    Child *child = child_claim(handle);
    int64_t pid;
    if (child == NULL) return 0;
    pid = child->pid;
    children_lock_release();
    return pid;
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
