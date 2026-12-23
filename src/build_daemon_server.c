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
   time, each with the client's working directory,
   environment, and captured stdout and stderr, so a daemon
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

static char *read_whole(const char *path, size_t *length_out) {
    FILE *file = fopen(path, "rb");
    char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    *length_out = 0;
    if (file == NULL) return copy_text("");
    for (;;) {
        size_t read;
        if (length + 65536 + 1 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (char *)realloc(data, capacity);
            if (data == NULL) {
                fputs("freya: error[E1008]: out of memory\n", stderr);
                exit(2);
            }
        }
        read = fread(data + length, 1, 65536, file);
        length += read;
        if (read < 65536) break;
        if (length > 64 * 1024 * 1024) break;
    }
    fclose(file);
    if (data == NULL) return copy_text("");
    data[length] = '\0';
    *length_out = length;
    return data;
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
                                  "freya-daemon-v1");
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

/* Captured standard streams for one build. */
typedef struct {
    char *stdout_path;
    char *stderr_path;
#if defined(_WIN32)
    int saved_stdout_fd;
    int saved_stderr_fd;
    HANDLE saved_stdout_handle;
    HANDLE saved_stderr_handle;
#else
    int saved_stdout_fd;
    int saved_stderr_fd;
#endif
} Capture;

static int capture_begin(Daemon *daemon, Capture *capture) {
    static unsigned long counter = 0;
    char name[128];
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    counter++;
    snprintf(name, sizeof name, "capture-%ld-%lu.out", pid,
             counter);
    capture->stdout_path =
        freya_build_join_path(daemon->paths.state_dir, name);
    snprintf(name, sizeof name, "capture-%ld-%lu.err", pid,
             counter);
    capture->stderr_path =
        freya_build_join_path(daemon->paths.state_dir, name);
    if (capture->stdout_path == NULL ||
        capture->stderr_path == NULL) {
        return 0;
    }
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32)
    {
        int out_fd = _open(capture->stdout_path,
                           _O_CREAT | _O_TRUNC | _O_WRONLY |
                               _O_BINARY,
                           0600);
        int err_fd = _open(capture->stderr_path,
                           _O_CREAT | _O_TRUNC | _O_WRONLY |
                               _O_BINARY,
                           0600);
        if (out_fd < 0 || err_fd < 0) return 0;
        capture->saved_stdout_fd = _dup(1);
        capture->saved_stderr_fd = _dup(2);
        capture->saved_stdout_handle =
            GetStdHandle(STD_OUTPUT_HANDLE);
        capture->saved_stderr_handle =
            GetStdHandle(STD_ERROR_HANDLE);
        _dup2(out_fd, 1);
        _dup2(err_fd, 2);
        SetStdHandle(STD_OUTPUT_HANDLE,
                     (HANDLE)_get_osfhandle(out_fd));
        SetStdHandle(STD_ERROR_HANDLE,
                     (HANDLE)_get_osfhandle(err_fd));
        _close(out_fd);
        _close(err_fd);
    }
#else
    {
        int out_fd = open(capture->stdout_path,
                          O_CREAT | O_TRUNC | O_WRONLY, 0600);
        int err_fd = open(capture->stderr_path,
                          O_CREAT | O_TRUNC | O_WRONLY, 0600);
        if (out_fd < 0 || err_fd < 0) return 0;
        capture->saved_stdout_fd = dup(STDOUT_FILENO);
        capture->saved_stderr_fd = dup(STDERR_FILENO);
        dup2(out_fd, STDOUT_FILENO);
        dup2(err_fd, STDERR_FILENO);
        close(out_fd);
        close(err_fd);
    }
#endif
    return 1;
}

static void capture_end(Capture *capture) {
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32)
    SetStdHandle(STD_OUTPUT_HANDLE,
                 capture->saved_stdout_handle);
    SetStdHandle(STD_ERROR_HANDLE,
                 capture->saved_stderr_handle);
    _dup2(capture->saved_stdout_fd, 1);
    _dup2(capture->saved_stderr_fd, 2);
    _close(capture->saved_stdout_fd);
    _close(capture->saved_stderr_fd);
#else
    dup2(capture->saved_stdout_fd, STDOUT_FILENO);
    dup2(capture->saved_stderr_fd, STDERR_FILENO);
    close(capture->saved_stdout_fd);
    close(capture->saved_stderr_fd);
#endif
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
    const char *cwd = request->fields[4];
    int argc = atoi(request->fields[5]);
    size_t env_at = 6 + (size_t)argc + 1;
    size_t env_count =
        (size_t)strtol(request->fields[6 + (size_t)argc],
                       NULL, 10);
    char **argv;
    char saved_cwd[4096];
    Environment snapshot;
    Capture capture;
    int status;
    int i;
    char *stdout_data;
    char *stderr_data;
    size_t stdout_length;
    size_t stderr_length;
    argv = (char **)calloc((size_t)argc + 1, sizeof *argv);
    if (argv == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    for (i = 0; i < argc; i++) {
        argv[i] = request->fields[6 + i];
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
    memset(&capture, 0, sizeof capture);
    if (!capture_begin(daemon, &capture)) {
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
    capture_end(&capture);
    stdout_data =
        read_whole(capture.stdout_path, &stdout_length);
    stderr_data =
        read_whole(capture.stderr_path, &stderr_length);
    remove(capture.stdout_path);
    remove(capture.stderr_path);
    free(capture.stdout_path);
    free(capture.stderr_path);
    restore_cwd(saved_cwd);
    environment_restore(&snapshot);
    free(argv);
    if (status == FREYA_DAEMON_DISABLED_STATUS) {
        send_response(queued->socket, "disabled", 0,
                      stdout_data, stdout_length, stderr_data,
                      stderr_length);
    } else {
        send_response(queued->socket, "ok", status,
                      stdout_data, stdout_length, stderr_data,
                      stderr_length);
    }
    free(stdout_data);
    free(stderr_data);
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

static int request_is_valid(const FreyaDaemonMessage *request,
                            const char *token) {
    int argc;
    long env_count;
    if (request->count < 7 ||
        strcmp(request->fields[0], "freya-daemon-v1") != 0 ||
        strcmp(request->fields[1], token) != 0) {
        return 0;
    }
    argc = atoi(request->fields[5]);
    if (argc < 0 || argc > 10000 ||
        request->count < 6 + (size_t)argc + 1) {
        return 0;
    }
    env_count =
        strtol(request->fields[6 + (size_t)argc], NULL, 10);
    if (env_count < 0 || env_count > 100000 ||
        request->count !=
            6 + (size_t)argc + 1 + (size_t)env_count) {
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
    daemon.worker =
        CreateThread(NULL, 8u * 1024u * 1024u, worker_main,
                     &daemon, 0, NULL);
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
        freya_daemon_socket_timeouts(client, 5000, 5000);
        if (!freya_daemon_message_recv(client, &request) ||
            !request_is_valid(&request, daemon.token)) {
            freya_daemon_message_free(&request);
            freya_daemon_socket_close(client);
            continue;
        }
        if (strcmp(request.fields[2], "ping") == 0 ||
            strcmp(request.fields[2], "status") == 0) {
            send_response(client, "ok", 0, "", 0, "", 0);
            freya_daemon_message_free(&request);
            freya_daemon_socket_close(client);
        } else if (strcmp(request.fields[2], "stop") == 0) {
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
        } else if (strcmp(request.fields[2], "build") == 0) {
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
