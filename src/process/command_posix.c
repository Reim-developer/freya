#define _POSIX_C_SOURCE 200809L

#if !defined(_WIN32)

#include "process/command_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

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
char *freya_cmd_resolve_program(const char *program, const EnvList *env) {
    const char *path;
    const char *cursor;
    if (strchr(program, '/') != NULL) {
        return freya_cmd_duplicate_text(program);
    }
    path = freya_cmd_env_list_get(env, "PATH");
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

int freya_cmd_posix_spawn(const FreyaCommandSpec *spec, Child *child,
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

    if (!freya_cmd_env_build(spec, &env)) {
        *error_out = freya_cmd_duplicate_text(
            "process::command environment entry must be NAME=value");
        return 0;
    }
    program = freya_cmd_resolve_program(spec->argv[0], &env);
    if (program == NULL) {
        *error_out = freya_cmd_error_format(spec->argv[0],
                                  "program not found in PATH");
        goto done;
    }
    argv = (char **)calloc(spec->argc + 1, sizeof *argv);
    envp = (char **)calloc(env.count + 1, sizeof *envp);
    if (argv == NULL || envp == NULL) {
        *error_out = freya_cmd_duplicate_text("out of memory");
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
        *error_out = freya_cmd_os_error_text("process::command pipe");
        goto done;
    }
    if (!set_cloexec(error_pipe[1])) {
        *error_out = freya_cmd_os_error_text("process::command pipe");
        goto done;
    }
    pid = fork();
    if (pid < 0) {
        *error_out = freya_cmd_os_error_text("process::command fork");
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
            *error_out = freya_cmd_os_error_text(spec->argv[0]);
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
    freya_cmd_env_list_free(&env);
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

void freya_cmd_posix_kill(Child *child) {
    if (!child->reaped && child->pid > 0) {
        kill((pid_t)child->pid, SIGKILL);
    }
}

/* Drives stdin/stdout/stderr until the child exits and both
   captured streams reach EOF, or the deadline passes (kill,
   timed_out). Returns 0 only on capture overflow. */
int freya_cmd_posix_wait(Child *child, int64_t timeout_ms) {
    int64_t deadline =
        timeout_ms > 0 ? freya_cmd_monotonic_ms() + timeout_ms : 0;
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
                child->stdin_closed = 1;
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
                child->stdin_closed = 1;
            }
            return !child->out.overflow && !child->err.overflow;
        }
        if (deadline > 0 && !child->timed_out &&
            freya_cmd_monotonic_ms() >= deadline) {
            child->timed_out = 1;
            freya_cmd_posix_kill(child);
        }
        if (count == 0) {
            /* Nothing to poll (inherited streams): wait. */
            if (deadline > 0 && !child->timed_out) {
                int64_t remaining = deadline - freya_cmd_monotonic_ms();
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
                if (!freya_cmd_capture_append(&child->out, buffer, (size_t)got)) {
                    freya_cmd_posix_kill(child);
                }
            } else if (got == 0 ||
                       (got < 0 && errno != EAGAIN && errno != EINTR)) {
                close(child->stdout_fd);
                child->stdout_fd = -1;
                child->out_eof = 1;
            }
        }
        if (stderr_index >= 0 && fds[stderr_index].revents != 0) {
            char buffer[65536];
            ssize_t got = read(child->stderr_fd, buffer, sizeof buffer);
            if (got > 0) {
                if (!freya_cmd_capture_append(&child->err, buffer, (size_t)got)) {
                    freya_cmd_posix_kill(child);
                }
            } else if (got == 0 ||
                       (got < 0 && errno != EAGAIN && errno != EINTR)) {
                close(child->stderr_fd);
                child->stderr_fd = -1;
                child->err_eof = 1;
            }
        }
    }
    posix_reap(child, 1);
    return !child->out.overflow && !child->err.overflow;
}

/* ---- Interactive pipes ---- */

/* Stream 0 is stdout, stream 1 is stderr; the three
   accessors keep that dispatch in one place. */
static Capture *pipe_capture(Child *child, int stream) {
    return stream == 0 ? &child->out : &child->err;
}

static int *pipe_fd(Child *child, int stream) {
    return stream == 0 ? &child->stdout_fd : &child->stderr_fd;
}

static int *pipe_eof(Child *child, int stream) {
    return stream == 0 ? &child->out_eof : &child->err_eof;
}

/* One poll step over both captured streams, appending what
   arrives to the captures so reading one stream can never
   deadlock on the other filling its pipe. Returns 0 with a
   malloc'd error on overflow or a poll failure. */
static int pipe_pump(Child *child, int64_t timeout_ms,
                     char **error_out) {
    struct pollfd fds[2];
    int count = 0;
    int index[2] = {-1, -1};
    int stream;
    int ready;
    for (stream = 0; stream < 2; stream++) {
        int fd = *pipe_fd(child, stream);
        if (fd >= 0) {
            index[stream] = count;
            fds[count].fd = fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            count++;
        }
    }
    if (count == 0) {
        return 1;
    }
    ready = poll(fds, (nfds_t)count,
                 timeout_ms > 60000 ? 60000 : (int)timeout_ms);
    if (ready < 0) {
        if (errno == EINTR) return 1;
        *error_out = freya_cmd_os_error_text("process::command read pipe");
        return 0;
    }
    for (stream = 0; stream < 2; stream++) {
        char buffer[65536];
        ssize_t got;
        if (index[stream] < 0 || fds[index[stream]].revents == 0) {
            continue;
        }
        got = read(*pipe_fd(child, stream), buffer, sizeof buffer);
        if (got > 0) {
            if (!freya_cmd_capture_append(pipe_capture(child, stream),
                                          buffer, (size_t)got)) {
                freya_cmd_posix_kill(child);
                *error_out = freya_cmd_duplicate_text(
                    "process::command captured output exceeds the "
                    "64 MiB limit");
                return 0;
            }
        } else if (got == 0 ||
                   (got < 0 && errno != EAGAIN && errno != EINTR)) {
            close(*pipe_fd(child, stream));
            *pipe_fd(child, stream) = -1;
            *pipe_eof(child, stream) = 1;
        }
    }
    return 1;
}

int freya_cmd_posix_read_pipe(Child *child, int stream,
                              int64_t max_bytes,
                              int64_t timeout_ms,
                              FreyaPipeRead *read_out) {
    int64_t deadline = freya_cmd_monotonic_ms() + timeout_ms;
    for (;;) {
        Capture *capture = pipe_capture(child, stream);
        int64_t remaining;
        if (capture->length > 0) {
            read_out->data = freya_cmd_capture_take(
                capture, (size_t)max_bytes, &read_out->length);
            if (read_out->data == NULL) {
                read_out->error =
                    freya_cmd_duplicate_text("out of memory");
                return 0;
            }
            return 1;
        }
        if (*pipe_eof(child, stream) || *pipe_fd(child, stream) < 0) {
            *pipe_eof(child, stream) = 1;
            read_out->eof = 1;
            return 1;
        }
        remaining = deadline - freya_cmd_monotonic_ms();
        if (remaining <= 0) {
            read_out->timed_out = 1;
            return 1;
        }
        if (!pipe_pump(child, remaining, &read_out->error)) {
            return 0;
        }
    }
}

int freya_cmd_posix_write_stdin(Child *child, const char *data,
                                size_t length, int64_t timeout_ms,
                                int64_t *written_out,
                                char **error_out) {
    int64_t deadline = freya_cmd_monotonic_ms() + timeout_ms;
    size_t sent = 0;
    if (child->stdin_fd < 0) {
        *error_out =
            freya_cmd_duplicate_text("process::command stdin is closed");
        return 0;
    }
    while (sent < length) {
        int64_t remaining = deadline - freya_cmd_monotonic_ms();
        struct pollfd fd;
        int ready;
        ssize_t wrote;
        if (remaining <= 0) {
            break;
        }
        fd.fd = child->stdin_fd;
        fd.events = POLLOUT;
        fd.revents = 0;
        ready = poll(&fd, 1, remaining > 60000 ? 60000
                                               : (int)remaining);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0 || fd.revents == 0) {
            continue;
        }
        wrote = write(child->stdin_fd, data + sent, length - sent);
        if (wrote > 0) {
            sent += (size_t)wrote;
            continue;
        }
        if (wrote < 0 && (errno == EAGAIN || errno == EINTR)) {
            continue;
        }
        /* Broken pipe: a partial write reports its bytes, an
           empty one is the error itself. */
        if (sent == 0) {
            *error_out = freya_cmd_os_error_text(
                "process::command write stdin");
            return 0;
        }
        break;
    }
    *written_out = (int64_t)sent;
    return 1;
}

void freya_cmd_posix_close_stdin(Child *child) {
    if (child->stdin_fd >= 0) {
        close(child->stdin_fd);
        child->stdin_fd = -1;
    }
}

#else

/* The Windows engine is command_windows.c; this translation
   unit is empty there. */
typedef int freya_cmd_posix_unused;

#endif
