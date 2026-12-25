#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
extern char **environ;
#endif

#include "build_daemon_internal.h"
#include "cli_internal.h"
#include "freya/build_file.h"

/* The persistent build server. One daemon serves one
   project root: the accept loop answers ping, status, and
   stop while a worker thread runs queued builds one at a
   time, each with the client's working directory and
   environment, streaming stdout and stderr to the client
   as the build produces them, so a daemon
   build is indistinguishable from a local build except
   that the analyzed and prepared graph is cached across
   invocations (freya_daemon_cache_lookup/store, consulted
   by the declared build path while serving). The daemon
   exits after its idle period, on stop, on SIGTERM/SIGINT,
   or when the project stops declaring daemon mode. */

typedef struct QueuedBuild {
    FreyaDaemonSocket socket;
    FreyaDaemonMessage request;
    struct QueuedBuild *next;
} QueuedBuild;

typedef struct {
    FreyaDaemonPaths paths;
    char *token;
    FreyaDaemonSocket listener;
    int idle_seconds;
#if defined(_WIN32)
    CRITICAL_SECTION mutex;
    CONDITION_VARIABLE cond;
    HANDLE worker;
#else
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    pthread_t worker;
#endif
    QueuedBuild *head;
    QueuedBuild *tail;
    int busy;
    int shutdown;
    int shutdown_after_build;
    int stop_pending;
    FreyaDaemonSocket stop_socket;
    time_t last_activity;
} Daemon;

static volatile sig_atomic_t signal_shutdown;
static int serving;

/* The prepared-graph cache. Worker thread only. */
static char *cache_build_file;
static FreyaDeclaredGraph cache_graph;
static char *cache_fingerprint;
static int cache_valid;

int freya_daemon_serving(void) { return serving; }

int freya_daemon_cache_lookup(const char *build_file_abs,
                              FreyaDeclaredGraph *graph_out) {
    char *fingerprint;
    int hit;
    if (!cache_valid ||
        strcmp(cache_build_file, build_file_abs) != 0) {
        return 0;
    }
    fingerprint =
        freya_declared_graph_fingerprint(&cache_graph);
    hit = strcmp(fingerprint, cache_fingerprint) == 0;
    free(fingerprint);
    if (!hit) return 0;
    freya_declared_graph_clone(&cache_graph, graph_out);
    return 1;
}

void freya_daemon_cache_store(
    const char *build_file_abs,
    const FreyaDeclaredGraph *prepared_graph) {
    FreyaDeclaredGraph clone;
    char *fingerprint =
        freya_declared_graph_fingerprint(prepared_graph);
    char *build_file_copy =
        (char *)malloc(strlen(build_file_abs) + 1);
    if (build_file_copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    strcpy(build_file_copy, build_file_abs);
    freya_declared_graph_clone(prepared_graph, &clone);
    if (cache_valid) {
        freya_declared_graph_free(&cache_graph);
        free(cache_build_file);
        free(cache_fingerprint);
    }
    cache_graph = clone;
    cache_build_file = build_file_copy;
    cache_fingerprint = fingerprint;
    cache_valid = 1;
}

static void daemon_lock(Daemon *daemon) {
#if defined(_WIN32)
    EnterCriticalSection(&daemon->mutex);
#else
    pthread_mutex_lock(&daemon->mutex);
#endif
}

static void daemon_unlock(Daemon *daemon) {
#if defined(_WIN32)
    LeaveCriticalSection(&daemon->mutex);
#else
    pthread_mutex_unlock(&daemon->mutex);
#endif
}

static void daemon_wait(Daemon *daemon) {
#if defined(_WIN32)
    SleepConditionVariableCS(&daemon->cond, &daemon->mutex,
                             INFINITE);
#else
    pthread_cond_wait(&daemon->cond, &daemon->mutex);
#endif
}

static void daemon_signal(Daemon *daemon) {
#if defined(_WIN32)
    WakeConditionVariable(&daemon->cond);
#else
    pthread_cond_signal(&daemon->cond);
#endif
}

static void daemon_broadcast(Daemon *daemon) {
#if defined(_WIN32)
    WakeAllConditionVariable(&daemon->cond);
#else
    pthread_cond_broadcast(&daemon->cond);
#endif
}

static char *copy_text(const char *text) {
    char *copy = (char *)malloc(strlen(text) + 1);
    if (copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    strcpy(copy, text);
    return copy;
}

static void send_response(FreyaDaemonSocket socket_handle,
                          const char *status, int exit_code,
                          const char *stdout_data,
                          size_t stdout_length,
                          const char *stderr_data,
                          size_t stderr_length) {
    FreyaDaemonMessage response;
    char number[32];
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    memset(&response, 0, sizeof response);
    freya_daemon_message_add_text(&response,
                                  FREYA_DAEMON_MAGIC);
    freya_daemon_message_add_text(&response, status);
    snprintf(number, sizeof number, "%d", exit_code);
    freya_daemon_message_add_text(&response, number);
    freya_daemon_message_add(&response, stdout_data,
                             stdout_length);
    freya_daemon_message_add(&response, stderr_data,
                             stderr_length);
    snprintf(number, sizeof number, "%ld", pid);
    freya_daemon_message_add_text(&response, number);
    freya_daemon_message_send(socket_handle, &response);
    freya_daemon_message_free(&response);
}

/* Environment snapshot and restore. A build runs with the
   client's environment exactly, because toolchain programs
   resolve through it; the daemon's own environment is
   restored afterwards. */
typedef struct {
    char **entries;
    size_t count;
} Environment;

static Environment environment_snapshot(void) {
    Environment snapshot;
    size_t i;
#if defined(_WIN32)
    char **environment = _environ;
#else
    char **environment = environ;
#endif
    snapshot.count = 0;
    if (environment != NULL) {
        while (environment[snapshot.count] != NULL) {
            snapshot.count++;
        }
    }
    snapshot.entries = (char **)calloc(
        snapshot.count == 0 ? 1 : snapshot.count,
        sizeof *snapshot.entries);
    if (snapshot.entries == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    for (i = 0; i < snapshot.count; i++) {
        snapshot.entries[i] = copy_text(environment[i]);
    }
    return snapshot;
}

static void environment_set_entry(const char *entry) {
    const char *equals = strchr(entry, '=');
    char *name;
    if (equals == NULL || equals == entry) return;
    name = (char *)malloc((size_t)(equals - entry) + 1);
    if (name == NULL) return;
    memcpy(name, entry, (size_t)(equals - entry));
    name[equals - entry] = '\0';
#if defined(_WIN32)
    _putenv_s(name, equals + 1);
#else
    setenv(name, equals + 1, 1);
#endif
    free(name);
}

static void environment_delete_name(const char *name,
                                    size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) return;
    memcpy(copy, name, length);
    copy[length] = '\0';
#if defined(_WIN32)
    _putenv_s(copy, "");
#else
    unsetenv(copy);
#endif
    free(copy);
}

static int environment_has(const FreyaDaemonMessage *request,
                           size_t env_at, size_t env_count,
                           const char *name, size_t length) {
    size_t i;
    for (i = 0; i < env_count; i++) {
        const char *entry = request->fields[env_at + i];
        const char *equals = strchr(entry, '=');
        if (equals != NULL &&
            (size_t)(equals - entry) == length &&
            memcmp(entry, name, length) == 0) {
            return 1;
        }
    }
    return 0;
}

static void environment_apply(const FreyaDaemonMessage *request,
                              size_t env_at, size_t env_count) {
    Environment current = environment_snapshot();
    size_t i;
    for (i = 0; i < current.count; i++) {
        const char *equals = strchr(current.entries[i], '=');
        if (equals != NULL &&
            !environment_has(request, env_at, env_count,
                             current.entries[i],
                             (size_t)(equals -
                                      current.entries[i]))) {
            environment_delete_name(
                current.entries[i],
                (size_t)(equals - current.entries[i]));
        }
        free(current.entries[i]);
    }
    free(current.entries);
    for (i = 0; i < env_count; i++) {
        environment_set_entry(request->fields[env_at + i]);
    }
}

static void environment_restore(Environment *snapshot) {
    Environment current = environment_snapshot();
    size_t i;
    for (i = 0; i < current.count; i++) {
        const char *equals = strchr(current.entries[i], '=');
        int kept = 0;
        size_t m;
        if (equals != NULL) {
            for (m = 0; m < snapshot->count; m++) {
                const char *snapshot_equals =
                    strchr(snapshot->entries[m], '=');
                if (snapshot_equals != NULL &&
                    (size_t)(snapshot_equals -
                             snapshot->entries[m]) ==
                        (size_t)(equals -
                                 current.entries[i]) &&
                    memcmp(snapshot->entries[m],
                           current.entries[i],
                           (size_t)(equals -
                                    current.entries[i])) ==
                        0) {
                    kept = 1;
                }
            }
            if (!kept) {
                environment_delete_name(
                    current.entries[i],
                    (size_t)(equals - current.entries[i]));
            }
        }
        free(current.entries[i]);
    }
    free(current.entries);
    for (i = 0; i < snapshot->count; i++) {
        environment_set_entry(snapshot->entries[i]);
        free(snapshot->entries[i]);
    }
    free(snapshot->entries);
}

/* Streamed standard streams for one build. The build's
   stdout and stderr are pipes, one reader thread per
   stream forwards fixed-size chunks to the client as
   "output" messages while the build runs, and the final
   response (status word and exit code, empty output
   fields) follows only after forwarding ends. Ordering is
   exact within each stream; chunks from the two streams
   are serialized on the socket in the order the readers
   receive them, and each chunk names its stream, so the
   client writes stdout to stdout and stderr to stderr.
   Buffering is bounded by construction: a reader holds one
   chunk and sends it before reading more, so a slow client
   back-pressures the pipe and then the producer instead of
   growing daemon memory, and output of any size streams
   without a truncation limit. A client that disconnects
   turns forwarding into drain-and-discard, so the build
   still runs to completion and never blocks on a full
   pipe. A process the build leaves running holding the
   streams open does not hold the client either: once the
   build has returned, forwarding ends when both streams
   close or after a grace period with no output, and later
   output from such a process is discarded by the readers,
   which keep draining until it exits or closes them. */
#define FREYA_DAEMON_STREAM_CHUNK 16384
#define FREYA_DAEMON_STREAM_GRACE_MS 2000
#define FREYA_DAEMON_STREAM_STABLE_MS 250

typedef struct {
    FreyaDaemonSocket socket;
    long pid;
#if defined(_WIN32)
    CRITICAL_SECTION mutex;
    CONDITION_VARIABLE cond;
#else
    pthread_mutex_t mutex;
    pthread_cond_t cond;
#endif
    int saved_stdout_fd;
    int saved_stderr_fd;
    int closed;       /* final response may be sent */
    int send_failed;  /* client gone: drain and discard */
    int readers_done;
    int readers_reading;
    int references;   /* worker plus one per reader */
    long long last_chunk_ms;
} StreamCapture;

typedef struct {
    StreamCapture *capture;
    int read_fd;
    int is_stderr;
} StreamReader;

static long long stream_now_ms(void) {
#if defined(_WIN32)
    return (long long)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 +
           (long long)(now.tv_nsec / 1000000);
#endif
}

static void stream_lock(StreamCapture *capture) {
#if defined(_WIN32)
    EnterCriticalSection(&capture->mutex);
#else
    pthread_mutex_lock(&capture->mutex);
#endif
}

static void stream_unlock(StreamCapture *capture) {
#if defined(_WIN32)
    LeaveCriticalSection(&capture->mutex);
#else
    pthread_mutex_unlock(&capture->mutex);
#endif
}

static void stream_broadcast(StreamCapture *capture) {
#if defined(_WIN32)
    WakeAllConditionVariable(&capture->cond);
#else
    pthread_cond_broadcast(&capture->cond);
#endif
}

/* Waits with the capture mutex held, for at most ms. */
static void stream_wait_ms(StreamCapture *capture, int ms) {
#if defined(_WIN32)
    SleepConditionVariableCS(&capture->cond,
                             &capture->mutex, (DWORD)ms);
#else
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += (long)ms * 1000000L;
    while (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_nsec -= 1000000000L;
        deadline.tv_sec++;
    }
    pthread_cond_timedwait(&capture->cond, &capture->mutex,
                           &deadline);
#endif
}

static void stream_capture_release(StreamCapture *capture) {
    int last;
    stream_lock(capture);
    capture->references--;
    last = capture->references == 0;
    stream_unlock(capture);
    if (!last) return;
#if defined(_WIN32)
    DeleteCriticalSection(&capture->mutex);
#else
    pthread_mutex_destroy(&capture->mutex);
    pthread_cond_destroy(&capture->cond);
#endif
    free(capture);
}

static int stream_pipe(int fds[2]) {
#if defined(_WIN32)
    return _pipe(fds, 65536, _O_BINARY) == 0;
#else
    int flags;
    if (pipe(fds) != 0) return 0;
    /* Children inherit the write ends through stdout and
       stderr; the read ends stay in the daemon. */
    flags = fcntl(fds[0], F_GETFD, 0);
    if (flags >= 0) {
        fcntl(fds[0], F_SETFD, flags | FD_CLOEXEC);
    }
    return 1;
#endif
}

static int stream_dup(int fd) {
#if defined(_WIN32)
    return _dup(fd);
#else
    int copy = dup(fd);
    int flags;
    if (copy < 0) return copy;
    flags = fcntl(copy, F_GETFD, 0);
    if (flags >= 0) {
        fcntl(copy, F_SETFD, flags | FD_CLOEXEC);
    }
    return copy;
#endif
}

static int stream_dup2(int from, int to) {
#if defined(_WIN32)
    return _dup2(from, to);
#else
    return dup2(from, to);
#endif
}

static void stream_close_fd(int fd) {
    if (fd < 0) return;
#if defined(_WIN32)
    _close(fd);
#else
    close(fd);
#endif
}

/* Sends one chunk as an "output" message. The capture
   mutex serializes the two readers and the final
   response, so chunk bytes never interleave on the wire
   and no chunk follows the final response. */
static void stream_send_chunk(StreamCapture *capture,
                              int is_stderr,
                              const char *data,
                              size_t length) {
    FreyaDaemonMessage message;
    char number[32];
    stream_lock(capture);
    if (capture->closed || capture->send_failed) {
        stream_unlock(capture);
        return;
    }
    memset(&message, 0, sizeof message);
    freya_daemon_message_add_text(&message,
                                  FREYA_DAEMON_MAGIC);
    freya_daemon_message_add_text(&message, "output");
    freya_daemon_message_add_text(
        &message, is_stderr ? "stderr" : "stdout");
    freya_daemon_message_add(&message, data, length);
    snprintf(number, sizeof number, "%ld", capture->pid);
    freya_daemon_message_add_text(&message, number);
    if (!freya_daemon_message_send(capture->socket,
                                   &message)) {
        capture->send_failed = 1;
    }
    stream_unlock(capture);
    freya_daemon_message_free(&message);
}

#if defined(_WIN32)
static DWORD WINAPI stream_reader_main(void *argument)
#else
static void *stream_reader_main(void *argument)
#endif
{
    StreamReader *reader = (StreamReader *)argument;
    StreamCapture *capture = reader->capture;
    char buffer[FREYA_DAEMON_STREAM_CHUNK];
    for (;;) {
        long count;
        stream_lock(capture);
        capture->readers_reading++;
        stream_broadcast(capture);
        stream_unlock(capture);
#if defined(_WIN32)
        count = (long)_read(reader->read_fd, buffer,
                            (unsigned int)sizeof buffer);
#else
        count = (long)read(reader->read_fd, buffer,
                           sizeof buffer);
#endif
        stream_lock(capture);
        capture->readers_reading--;
        if (count > 0) {
            capture->last_chunk_ms = stream_now_ms();
        }
        stream_broadcast(capture);
        stream_unlock(capture);
        if (count < 0) {
#if !defined(_WIN32)
            if (errno == EINTR) continue;
#endif
            break;
        }
        if (count == 0) break;
        stream_send_chunk(capture, reader->is_stderr,
                          buffer, (size_t)count);
    }
    stream_close_fd(reader->read_fd);
    stream_lock(capture);
    capture->readers_done++;
    stream_broadcast(capture);
    stream_unlock(capture);
    free(reader);
    stream_capture_release(capture);
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int stream_reader_start(StreamReader *reader) {
#if defined(_WIN32)
    HANDLE thread = CreateThread(NULL, 0,
                                 stream_reader_main,
                                 reader, 0, NULL);
    if (thread == NULL) return 0;
    CloseHandle(thread);
    return 1;
#else
    pthread_t thread;
    if (pthread_create(&thread, NULL, stream_reader_main,
                       reader) != 0) {
        return 0;
    }
    pthread_detach(thread);
    return 1;
#endif
}

/* Restores the daemon's own standard streams. The reader
   threads keep draining the pipes after this: closing the
   daemon's write ends is what lets them see end-of-file
   once every process the build started has exited or
   closed its copies. */
static void capture_restore(StreamCapture *capture) {
    fflush(stdout);
    fflush(stderr);
    stream_dup2(capture->saved_stdout_fd, 1);
    stream_dup2(capture->saved_stderr_fd, 2);
#if defined(_WIN32)
    /* Point the standard handles at the restored CRT
       descriptors. Saving GetStdHandle before the capture
       and restoring that value would install a dangling
       handle: it names the same handle descriptor 1 owned,
       which dup2 onto descriptor 1 closed. */
    SetStdHandle(STD_OUTPUT_HANDLE,
                 (HANDLE)_get_osfhandle(1));
    SetStdHandle(STD_ERROR_HANDLE,
                 (HANDLE)_get_osfhandle(2));
#endif
    stream_close_fd(capture->saved_stdout_fd);
    stream_close_fd(capture->saved_stderr_fd);
    capture->saved_stdout_fd = -1;
    capture->saved_stderr_fd = -1;
}

/* Redirects stdout and stderr into pipes drained by
   reader threads forwarding to the client socket.
   Returns NULL when the pipes or threads cannot be
   created, with the daemon streams restored. */
static StreamCapture *capture_begin(
    FreyaDaemonSocket socket_handle) {
    StreamCapture *capture =
        (StreamCapture *)calloc(1, sizeof *capture);
    int stdout_pipe[2] = {-1, -1};
    int stderr_pipe[2] = {-1, -1};
    int started = 0;
    int i;
    if (capture == NULL) return NULL;
    capture->socket = socket_handle;
#if defined(_WIN32)
    capture->pid = (long)GetCurrentProcessId();
    InitializeCriticalSection(&capture->mutex);
    InitializeConditionVariable(&capture->cond);
#else
    capture->pid = (long)getpid();
    pthread_mutex_init(&capture->mutex, NULL);
    pthread_cond_init(&capture->cond, NULL);
#endif
    capture->saved_stdout_fd = -1;
    capture->saved_stderr_fd = -1;
    capture->references = 3; /* worker plus two readers */
    capture->last_chunk_ms = stream_now_ms();
    if (!stream_pipe(stdout_pipe) ||
        !stream_pipe(stderr_pipe)) {
        stream_close_fd(stdout_pipe[0]);
        stream_close_fd(stdout_pipe[1]);
        stream_close_fd(stderr_pipe[0]);
        stream_close_fd(stderr_pipe[1]);
        capture->references = 1;
        stream_capture_release(capture);
        return NULL;
    }
    fflush(stdout);
    fflush(stderr);
    capture->saved_stdout_fd = stream_dup(1);
    capture->saved_stderr_fd = stream_dup(2);
    if (capture->saved_stdout_fd < 0 ||
        capture->saved_stderr_fd < 0 ||
        stream_dup2(stdout_pipe[1], 1) < 0 ||
        stream_dup2(stderr_pipe[1], 2) < 0) {
        if (capture->saved_stdout_fd >= 0) {
            stream_dup2(capture->saved_stdout_fd, 1);
            stream_close_fd(capture->saved_stdout_fd);
        }
        if (capture->saved_stderr_fd >= 0) {
            stream_dup2(capture->saved_stderr_fd, 2);
            stream_close_fd(capture->saved_stderr_fd);
        }
        stream_close_fd(stdout_pipe[0]);
        stream_close_fd(stdout_pipe[1]);
        stream_close_fd(stderr_pipe[0]);
        stream_close_fd(stderr_pipe[1]);
        capture->references = 1;
        stream_capture_release(capture);
        return NULL;
    }
#if defined(_WIN32)
    SetStdHandle(STD_OUTPUT_HANDLE,
                 (HANDLE)_get_osfhandle(1));
    SetStdHandle(STD_ERROR_HANDLE,
                 (HANDLE)_get_osfhandle(2));
#endif
    stream_close_fd(stdout_pipe[1]);
    stream_close_fd(stderr_pipe[1]);
    for (i = 0; i < 2; i++) {
        StreamReader *reader =
            (StreamReader *)malloc(sizeof *reader);
        if (reader == NULL) break;
        reader->capture = capture;
        reader->read_fd =
            i == 0 ? stdout_pipe[0] : stderr_pipe[0];
        reader->is_stderr = i == 1;
        if (!stream_reader_start(reader)) {
            free(reader);
            break;
        }
        started++;
    }
    if (started < 2) {
        /* No build ran yet, so restoring the streams
           closes the only write ends and every started
           reader sees end-of-file. */
        stream_lock(capture);
        capture->closed = 1;
        capture->references -= 2 - started;
        stream_unlock(capture);
        if (started == 0) {
            stream_close_fd(stdout_pipe[0]);
            stream_close_fd(stderr_pipe[0]);
        } else if (started == 1) {
            stream_close_fd(stderr_pipe[0]);
        }
        capture_restore(capture);
        stream_lock(capture);
        while (capture->readers_done < started) {
            stream_wait_ms(capture, 100);
        }
        stream_unlock(capture);
        stream_capture_release(capture);
        return NULL;
    }
    return capture;
}

/* Ends forwarding after the build returns: restores the
   daemon streams, waits for both pipes to close, and
   marks the capture closed so the caller may send the
   final response. A writer the build left behind cannot
   hold this open past the grace period once it stops
   producing output; its later output is discarded. */
static void capture_finish(StreamCapture *capture) {
    long long build_end_ms = stream_now_ms();
    long long stable_since_ms = 0;
    capture_restore(capture);
    stream_lock(capture);
    while (capture->readers_done < 2) {
        long long now = stream_now_ms();
        long long idle_since = capture->last_chunk_ms >
                                       build_end_ms
                                   ? capture->last_chunk_ms
                                   : build_end_ms;
        int idle = capture->readers_done +
                       capture->readers_reading >=
                   2;
        if (idle &&
            now - idle_since >=
                FREYA_DAEMON_STREAM_GRACE_MS) {
            /* Require the idle state to be stable, so a
               reader about to consume data already in its
               pipe is not cut off. */
            if (stable_since_ms == 0) {
                stable_since_ms = now;
            } else if (now - stable_since_ms >=
                       FREYA_DAEMON_STREAM_STABLE_MS) {
                break;
            }
        } else {
            stable_since_ms = 0;
        }
        stream_wait_ms(capture, 50);
    }
    capture->closed = 1;
    stream_broadcast(capture);
    stream_unlock(capture);
    stream_capture_release(capture);
}

/* Restores the daemon working directory after a build ran
   in the client's. A failure leaves the daemon in the
   client's directory, so it is reported on the daemon log
   instead of ignored; the next build still enters its own
   client directory explicitly. */
static void restore_cwd(const char *saved_cwd) {
#if defined(_WIN32)
    if (_chdir(saved_cwd) != 0) {
#else
    if (chdir(saved_cwd) != 0) {
#endif
        fprintf(stderr,
                "freya build daemon: error[E1105]: cannot restore working "
                "directory '%s': %s\n",
                saved_cwd, strerror(errno));
    }
}

/* Runs one queued build and replies. Returns the build
   status, or FREYA_DAEMON_DISABLED_STATUS. */
static int execute_build(Daemon *daemon,
                         QueuedBuild *queued) {
    FreyaDaemonMessage *request = &queued->request;
    const char *cwd = request->fields[2];
    int argc = atoi(request->fields[3]);
    size_t env_at = 4 + (size_t)argc + 1;
    size_t env_count =
        (size_t)strtol(request->fields[4 + (size_t)argc],
                       NULL, 10);
    char **argv;
    char saved_cwd[4096];
    Environment snapshot;
    StreamCapture *capture;
    int status;
    int i;
    argv = (char **)calloc((size_t)argc + 1, sizeof *argv);
    if (argv == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    for (i = 0; i < argc; i++) {
        argv[i] = request->fields[4 + i];
    }
    argv[argc] = NULL;
#if defined(_WIN32)
    if (_getcwd(saved_cwd, sizeof saved_cwd) == NULL) {
        strcpy(saved_cwd, daemon->paths.root);
    }
#else
    if (getcwd(saved_cwd, sizeof saved_cwd) == NULL) {
        strcpy(saved_cwd, daemon->paths.root);
    }
#endif
    snapshot = environment_snapshot();
    environment_apply(request, env_at, env_count);
#if defined(_WIN32)
    if (_chdir(cwd) != 0) {
#else
    if (chdir(cwd) != 0) {
#endif
        char message[8192];
        int length = snprintf(
            message, sizeof message,
            "freya build: error[E1105]: cannot enter working directory "
            "'%s'\n",
            cwd);
        send_response(queued->socket, "ok", 2, "", 0, message,
                      (size_t)length);
        environment_restore(&snapshot);
        free(argv);
        return 2;
    }
    capture = capture_begin(queued->socket);
    if (capture == NULL) {
        send_response(queued->socket, "error", 2, "", 0, "",
                      0);
        environment_restore(&snapshot);
        restore_cwd(saved_cwd);
        free(argv);
        return 2;
    }
    serving = 1;
    status = freya_build_command(argc, argv);
    serving = 0;
    /* Output already streamed to the client chunk by
       chunk; the final response carries only the status
       word and exit code. */
    capture_finish(capture);
    restore_cwd(saved_cwd);
    environment_restore(&snapshot);
    free(argv);
    if (status == FREYA_DAEMON_DISABLED_STATUS) {
        send_response(queued->socket, "disabled", 0, "", 0,
                      "", 0);
    } else {
        send_response(queued->socket, "ok", status, "", 0,
                      "", 0);
    }
    return status;
}

#if defined(_WIN32)
static DWORD WINAPI worker_main(void *argument)
#else
static void *worker_main(void *argument)
#endif
{
    Daemon *daemon = (Daemon *)argument;
    for (;;) {
        QueuedBuild *queued;
        int status;
        daemon_lock(daemon);
        while (daemon->head == NULL && !daemon->shutdown) {
            daemon_wait(daemon);
        }
        if (daemon->head == NULL) {
            daemon_unlock(daemon);
            break;
        }
        queued = daemon->head;
        daemon->head = queued->next;
        if (daemon->head == NULL) daemon->tail = NULL;
        daemon->busy = 1;
        daemon->last_activity = time(NULL);
        daemon_unlock(daemon);
        status = execute_build(daemon, queued);
        freya_daemon_socket_close(queued->socket);
        freya_daemon_message_free(&queued->request);
        free(queued);
        daemon_lock(daemon);
        daemon->busy = 0;
        daemon->last_activity = time(NULL);
        if (status == FREYA_DAEMON_DISABLED_STATUS) {
            /* The project no longer declares daemon mode:
               drain queued builds (each is answered the
               same way) and then exit. */
            daemon->shutdown_after_build = 1;
        }
        if (daemon->shutdown_after_build &&
            daemon->head == NULL) {
            daemon->shutdown = 1;
            daemon_broadcast(daemon);
            daemon_unlock(daemon);
            break;
        }
        daemon_unlock(daemon);
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

/* Body shape only: magic and token were validated
   from the auth frame before the body was read
   (freya_daemon_recv_authenticated). Fields are
   command, version, cwd, argc, argv, env count, env. */
static int request_is_valid(const FreyaDaemonMessage *request) {
    int argc;
    long env_count;
    if (request->count < 5) {
        return 0;
    }
    argc = atoi(request->fields[3]);
    if (argc < 0 || argc > 10000 ||
        request->count < 4 + (size_t)argc + 1) {
        return 0;
    }
    env_count =
        strtol(request->fields[4 + (size_t)argc], NULL, 10);
    if (env_count < 0 || env_count > 100000 ||
        request->count !=
            4 + (size_t)argc + 1 + (size_t)env_count) {
        return 0;
    }
    return 1;
}

#if !defined(_WIN32)
static void handle_signal(int signal_number) {
    (void)signal_number;
    signal_shutdown = 1;
}
#else
static BOOL WINAPI handle_console(DWORD event) {
    if (event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT ||
        event == CTRL_CLOSE_EVENT) {
        signal_shutdown = 1;
        return TRUE;
    }
    return FALSE;
}
#endif

int freya_daemon_serve(const char *root, int idle_seconds,
                       const char *argv0) {
    Daemon daemon;
    FreyaDaemonState state;
    void *lock;
    int held = 0;
    int port = 0;
    char *build_file;
    char *executable;
    memset(&daemon, 0, sizeof daemon);
    memset(&state, 0, sizeof state);
    /* Unbuffered stdout for the daemon's lifetime, set
       before any stdout I/O in this process: progress and
       diagnostics a build prints (the executor's
       per-action lines, build errors) must reach the
       stream pipe as they are written instead of waiting
       for a stdio buffer to fill, and switching buffering
       modes per build would call setvbuf after I/O on the
       stream, which is undefined behavior. Stderr is
       unbuffered by default. External tools the build
       runs keep whatever buffering they choose for a
       pipe. */
    setvbuf(stdout, NULL, _IONBF, 0);
    build_file = freya_build_join_path(root, "build.frey");
    if (build_file == NULL ||
        !freya_daemon_paths_for_build_file(build_file,
                                           &daemon.paths)) {
        fprintf(stderr,
                "freya daemon: error[E1105]: cannot resolve project root "
                "'%s'\n",
                root);
        free(build_file);
        return 2;
    }
    free(build_file);
    daemon.idle_seconds = idle_seconds;
    daemon.last_activity = time(NULL);
    daemon.stop_socket = FREYA_DAEMON_INVALID_SOCKET;
    lock = freya_daemon_lock_try(&daemon.paths, &held);
    if (lock == NULL) {
        if (held) {
            /* Another daemon already serves this project;
               the client that spawned this one will use
               the winner. */
            freya_daemon_paths_free(&daemon.paths);
            return 0;
        }
        fprintf(stderr,
                "freya daemon: error[E1105]: cannot lock '%s'\n",
                daemon.paths.lock_path);
        freya_daemon_paths_free(&daemon.paths);
        return 2;
    }
    daemon.token = freya_daemon_new_token();
    executable = freya_daemon_own_executable(argv0);
    daemon.listener = freya_daemon_listen(&port);
    if (daemon.token == NULL || executable == NULL ||
        daemon.listener == FREYA_DAEMON_INVALID_SOCKET) {
        fprintf(stderr,
                "freya daemon: error[E1105]: cannot start for '%s'\n",
                daemon.paths.root);
        free(executable);
        free(daemon.token);
        freya_daemon_lock_release(lock);
        freya_daemon_paths_free(&daemon.paths);
        return 2;
    }
    state.port = port;
#if defined(_WIN32)
    state.pid = (long)GetCurrentProcessId();
#else
    state.pid = (long)getpid();
#endif
    state.token = daemon.token;
    state.version = (char *)freya_daemon_version();
    state.executable = executable;
    if (!freya_daemon_write_state(&daemon.paths, &state)) {
        fprintf(stderr,
                "freya daemon: error[E1105]: cannot write state in '%s'\n",
                daemon.paths.state_dir);
        freya_daemon_socket_close(daemon.listener);
        free(executable);
        free(daemon.token);
        freya_daemon_lock_release(lock);
        freya_daemon_paths_free(&daemon.paths);
        return 2;
    }
#if defined(_WIN32)
    InitializeCriticalSection(&daemon.mutex);
    InitializeConditionVariable(&daemon.cond);
    SetConsoleCtrlHandler(handle_console, TRUE);
    daemon.worker = CreateThread(
        NULL, 8u * 1024u * 1024u, worker_main, &daemon,
        STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (daemon.worker == NULL) {
        fprintf(stderr, "freya daemon: error[E1105]: cannot start worker\n");
        freya_daemon_remove_state(&daemon.paths, daemon.token);
        freya_daemon_socket_close(daemon.listener);
        free(executable);
        free(daemon.token);
        freya_daemon_lock_release(lock);
        freya_daemon_paths_free(&daemon.paths);
        return 2;
    }
#else
    pthread_mutex_init(&daemon.mutex, NULL);
    pthread_cond_init(&daemon.cond, NULL);
    signal(SIGTERM, handle_signal);
    signal(SIGINT, handle_signal);
    {
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes,
                                  8u * 1024u * 1024u);
        if (pthread_create(&daemon.worker, &attributes,
                           worker_main, &daemon) != 0) {
            fprintf(stderr,
                    "freya daemon: error[E1105]: cannot start worker\n");
            pthread_attr_destroy(&attributes);
            freya_daemon_remove_state(&daemon.paths,
                                      daemon.token);
            freya_daemon_socket_close(daemon.listener);
            free(executable);
            free(daemon.token);
            freya_daemon_lock_release(lock);
            freya_daemon_paths_free(&daemon.paths);
            return 2;
        }
        pthread_attr_destroy(&attributes);
    }
#endif
    for (;;) {
        int timed_out = 0;
        FreyaDaemonSocket client;
        FreyaDaemonMessage request;
        daemon_lock(&daemon);
        if (daemon.shutdown || signal_shutdown) {
            daemon.shutdown = 1;
            daemon_broadcast(&daemon);
            daemon_unlock(&daemon);
            break;
        }
        if (!daemon.busy && daemon.head == NULL &&
            time(NULL) - daemon.last_activity >=
                daemon.idle_seconds) {
            daemon.shutdown = 1;
            daemon_broadcast(&daemon);
            daemon_unlock(&daemon);
            break;
        }
        daemon_unlock(&daemon);
        client =
            freya_daemon_accept(daemon.listener, 200,
                                &timed_out);
        if (client == FREYA_DAEMON_INVALID_SOCKET) {
            continue;
        }
        if (!freya_daemon_recv_authenticated(
                client, daemon.token,
                FREYA_DAEMON_AUTH_DEADLINE_MS, &request) ||
            !request_is_valid(&request)) {
            freya_daemon_message_free(&request);
            freya_daemon_socket_close(client);
            continue;
        }
        if (strcmp(request.fields[0], "ping") == 0 ||
            strcmp(request.fields[0], "status") == 0) {
            send_response(client, "ok", 0, "", 0, "", 0);
            freya_daemon_message_free(&request);
            freya_daemon_socket_close(client);
        } else if (strcmp(request.fields[0], "stop") == 0) {
            int busy;
            freya_daemon_message_free(&request);
            daemon_lock(&daemon);
            busy = daemon.busy || daemon.head != NULL;
            if (busy) {
                daemon.shutdown_after_build = 1;
                daemon.stop_pending = 1;
                daemon.stop_socket = client;
                daemon_unlock(&daemon);
            } else {
                daemon.shutdown = 1;
                daemon_broadcast(&daemon);
                daemon_unlock(&daemon);
                send_response(client, "ok", 0, "", 0, "", 0);
                freya_daemon_socket_close(client);
                break;
            }
        } else if (strcmp(request.fields[0], "build") == 0) {
            QueuedBuild *queued =
                (QueuedBuild *)calloc(1, sizeof *queued);
            if (queued == NULL) {
                freya_daemon_message_free(&request);
                freya_daemon_socket_close(client);
                continue;
            }
            queued->socket = client;
            queued->request = request;
            freya_daemon_socket_timeouts(client, 0, 0);
            daemon_lock(&daemon);
            if (daemon.tail == NULL) {
                daemon.head = queued;
            } else {
                daemon.tail->next = queued;
            }
            daemon.tail = queued;
            daemon_signal(&daemon);
            daemon_unlock(&daemon);
        } else {
            send_response(client, "error", 2, "", 0, "", 0);
            freya_daemon_message_free(&request);
            freya_daemon_socket_close(client);
        }
    }
    daemon_lock(&daemon);
    daemon.shutdown = 1;
    daemon_broadcast(&daemon);
    daemon_unlock(&daemon);
#if defined(_WIN32)
    WaitForSingleObject(daemon.worker, INFINITE);
    CloseHandle(daemon.worker);
#else
    pthread_join(daemon.worker, NULL);
#endif
    if (daemon.stop_pending) {
        send_response(daemon.stop_socket, "ok", 0, "", 0, "",
                      0);
        freya_daemon_socket_close(daemon.stop_socket);
    }
    /* Queued builds that never ran (shutdown raced them)
       get an explicit error, never silence. */
    while (daemon.head != NULL) {
        QueuedBuild *queued = daemon.head;
        daemon.head = queued->next;
        send_response(queued->socket, "error", 2, "", 0, "",
                      0);
        freya_daemon_socket_close(queued->socket);
        freya_daemon_message_free(&queued->request);
        free(queued);
    }
    freya_daemon_socket_close(daemon.listener);
    freya_daemon_remove_state(&daemon.paths, daemon.token);
    if (cache_valid) {
        freya_declared_graph_free(&cache_graph);
        free(cache_build_file);
        free(cache_fingerprint);
        cache_valid = 0;
    }
    free(executable);
    free(daemon.token);
    freya_daemon_lock_release(lock);
    freya_daemon_paths_free(&daemon.paths);
    return 0;
}
