#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

#include "build_daemon_internal.h"
#include "cli_internal.h"
#include "freya/build_file.h"

/* The build daemon client. A declared build routes here
   when build.frey sets set_daemon(true), when --daemon
   forces it, or when a daemon for the project is already
   running (so editing set_daemon(false) is seen by the
   daemon, which then shuts down and the client builds
   locally). The client starts the daemon when needed,
   replaces a stale or other-version daemon, and never
   falls back silently: a daemon that cannot start or does
   not answer is a diagnostic, because the project declared
   daemon mode explicitly. */

static void sleep_ms(int milliseconds) {
#if defined(_WIN32)
    Sleep((DWORD)milliseconds);
#else
    struct timespec duration;
    duration.tv_sec = milliseconds / 1000;
    duration.tv_nsec = (milliseconds % 1000) * 1000000L;
    nanosleep(&duration, NULL);
#endif
}

static char *current_directory(void) {
    char buffer[4096];
#if defined(_WIN32)
    if (_getcwd(buffer, sizeof buffer) == NULL) return NULL;
#else
    if (getcwd(buffer, sizeof buffer) == NULL) return NULL;
#endif
    return freya_build_cli_absolute_path(buffer);
}

/* Sends one request and reads the response. Build requests
   carry the client's working directory, argv, and
   environment, so the daemon builds exactly what the
   client would have built locally. With stream_output, the
   daemon's "output" messages are written to this process's
   stdout or stderr, as named by each chunk, and flushed as
   they arrive while the build runs; the final response
   then carries only the status word, exit code, any output
   produced before streaming could start, and pid. A chunk
   this process cannot write sets *output_error (when
   given) and draining continues, so the daemon never
   blocks on a client whose own output is closed. Returns
   1 with the final response fields. */
static int send_request(const FreyaDaemonState *state,
                        const char *command, const char *cwd,
                        int argc, char *const argv[],
                        int include_environment,
                        int timeout_ms, int stream_output,
                        int *output_error,
                        FreyaDaemonMessage *response) {
    FreyaDaemonMessage request;
    FreyaDaemonSocket socket_handle;
    char number[32];
    int i;
    int ok;
    memset(&request, 0, sizeof request);
    memset(response, 0, sizeof *response);
    /* The body carries no magic or token: those travel
       in the auth frame sent first, and the body -
       working directory, argv, and the full
       environment for a build - follows only after
       the daemon answers auth-ok, so it is never sent
       to a peer that has not proven it holds the
       token the state file named. */
    freya_daemon_message_add_text(&request, command);
    freya_daemon_message_add_text(&request,
                                  freya_daemon_version());
    freya_daemon_message_add_text(&request,
                                  cwd == NULL ? "." : cwd);
    snprintf(number, sizeof number, "%d", argc);
    freya_daemon_message_add_text(&request, number);
    for (i = 0; i < argc; i++) {
        freya_daemon_message_add_text(&request, argv[i]);
    }
    if (include_environment) {
        size_t count = 0;
        size_t at;
#if defined(_WIN32)
        char **environment = _environ;
#else
        char **environment = environ;
#endif
        if (environment != NULL) {
            while (environment[count] != NULL) count++;
        }
        snprintf(number, sizeof number, "%zu", count);
        freya_daemon_message_add_text(&request, number);
        for (at = 0; at < count; at++) {
            freya_daemon_message_add_text(&request,
                                          environment[at]);
        }
    } else {
        freya_daemon_message_add_text(&request, "0");
    }
    socket_handle = freya_daemon_connect(state->port, 2000);
    if (socket_handle == FREYA_DAEMON_INVALID_SOCKET) {
        freya_daemon_message_free(&request);
        return 0;
    }
    {
        FreyaDaemonMessage auth;
        FreyaDaemonMessage ack;
        int ack_deadline_ms =
            timeout_ms > 0 ? timeout_ms : 30000;
        memset(&auth, 0, sizeof auth);
        freya_daemon_message_add_text(&auth,
                                      FREYA_DAEMON_MAGIC);
        freya_daemon_message_add_text(&auth, state->token);
        freya_daemon_socket_timeouts(socket_handle,
                                     ack_deadline_ms,
                                     ack_deadline_ms);
        ok = freya_daemon_message_send(socket_handle, &auth);
        freya_daemon_message_free(&auth);
        if (ok) {
            ok = freya_daemon_message_recv_bounded(
                     socket_handle, &ack,
                     FREYA_DAEMON_MAX_AUTH_FIELD,
                     FREYA_DAEMON_MAX_AUTH_MESSAGE, 3,
                     ack_deadline_ms) &&
                 ack.count == 2 &&
                 strcmp(ack.fields[0], FREYA_DAEMON_MAGIC) ==
                     0 &&
                 strcmp(ack.fields[1], "auth-ok") == 0;
            freya_daemon_message_free(&ack);
        }
        if (!ok) {
            freya_daemon_message_free(&request);
            freya_daemon_socket_close(socket_handle);
            return 0;
        }
    }
    freya_daemon_socket_timeouts(socket_handle, timeout_ms,
                                 timeout_ms);
    ok = freya_daemon_message_send(socket_handle, &request);
    freya_daemon_message_free(&request);
    while (ok) {
        ok = freya_daemon_message_recv(socket_handle,
                                       response);
        if (!ok || !stream_output || response->count < 2 ||
            strcmp(response->fields[0],
                   FREYA_DAEMON_MAGIC) != 0 ||
            strcmp(response->fields[1], "output") != 0) {
            break;
        }
        if (response->count < 4 ||
            (strcmp(response->fields[2], "stdout") != 0 &&
             strcmp(response->fields[2], "stderr") != 0)) {
            ok = 0;
            break;
        }
        {
            FILE *stream =
                strcmp(response->fields[2], "stderr") == 0
                    ? stderr
                    : stdout;
            if (response->lengths[3] > 0 &&
                (fwrite(response->fields[3], 1,
                        response->lengths[3], stream) !=
                     response->lengths[3] ||
                 fflush(stream) != 0)) {
                if (output_error != NULL) {
                    *output_error = 1;
                }
            }
        }
        freya_daemon_message_free(response);
    }
    freya_daemon_socket_close(socket_handle);
    if (!ok || response->count < 6 ||
        strcmp(response->fields[0], FREYA_DAEMON_MAGIC) != 0) {
        freya_daemon_message_free(response);
        return 0;
    }
    return 1;
}

static int ping_daemon(const FreyaDaemonState *state,
                       long *pid_out) {
    FreyaDaemonMessage response;
    int ok;
    if (!send_request(state, "ping", NULL, 0, NULL, 0, 2000,
                      0, NULL, &response)) {
        return 0;
    }
    ok = strcmp(response.fields[1], "ok") == 0;
    if (ok && pid_out != NULL) {
        *pid_out = strtol(response.fields[5], NULL, 10);
    }
    freya_daemon_message_free(&response);
    return ok;
}

#if defined(_WIN32)
static char *quote_windows_arg(const char *arg) {
    size_t length = strlen(arg);
    char *result = (char *)malloc(length * 2 + 3);
    size_t at = 0;
    size_t i;
    int needs_quotes = length == 0;
    if (result == NULL) return NULL;
    for (i = 0; i < length; i++) {
        if (arg[i] == ' ' || arg[i] == '\t' ||
            arg[i] == '"') {
            needs_quotes = 1;
        }
    }
    if (!needs_quotes) {
        strcpy(result, arg);
        return result;
    }
    result[at++] = '"';
    for (i = 0; i < length; i++) {
        if (arg[i] == '"') {
            result[at++] = '\\';
            result[at++] = '"';
        } else if (arg[i] == '\\') {
            size_t run = i;
            size_t backslashes = 0;
            size_t m;
            while (run < length && arg[run] == '\\') {
                backslashes++;
                run++;
            }
            if (run >= length || arg[run] == '"') {
                for (m = 0; m < backslashes * 2; m++) {
                    result[at++] = '\\';
                }
            } else {
                for (m = 0; m < backslashes; m++) {
                    result[at++] = '\\';
                }
            }
            i = run - 1;
        } else {
            result[at++] = arg[i];
        }
    }
    result[at++] = '"';
    result[at] = '\0';
    return result;
}
#endif

/* Starts the daemon detached, with its output appended to
   the state directory log. Another client may win the
   race; the losing daemon sees the lock held and exits,
   and both clients then use the winner. */
static int spawn_daemon(const FreyaDaemonPaths *paths,
                        const char *executable,
                        int idle_seconds) {
    char idle_text[32];
    snprintf(idle_text, sizeof idle_text, "%d", idle_seconds);
    if (!freya_build_make_directories(paths->state_dir)) {
        return 0;
    }
#if defined(_WIN32)
    {
        SECURITY_ATTRIBUTES security;
        HANDLE log_handle;
        HANDLE null_handle;
        STARTUPINFOEXA startup;
        PROCESS_INFORMATION process;
        HANDLE inherited[2];
        SIZE_T attribute_size = 0;
        LPPROC_THREAD_ATTRIBUTE_LIST attributes = NULL;
        char *quoted_exe = quote_windows_arg(executable);
        char *quoted_root = quote_windows_arg(paths->root);
        char *command;
        size_t length;
        int ok;
        if (quoted_exe == NULL || quoted_root == NULL) {
            free(quoted_exe);
            free(quoted_root);
            return 0;
        }
        length = strlen(quoted_exe) + strlen(quoted_root) +
                 strlen(idle_text) + 64;
        command = (char *)malloc(length);
        if (command == NULL) {
            free(quoted_exe);
            free(quoted_root);
            return 0;
        }
        snprintf(command, length,
                 "%s daemon serve --root %s "
                 "--idle-seconds %s",
                 quoted_exe, quoted_root, idle_text);
        free(quoted_exe);
        free(quoted_root);
        memset(&security, 0, sizeof security);
        security.nLength = sizeof security;
        security.bInheritHandle = TRUE;
        log_handle = CreateFileA(
            paths->log_path, FILE_APPEND_DATA,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        null_handle = CreateFileA(
            "NUL", GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        memset(&startup, 0, sizeof startup);
        startup.StartupInfo.cb = sizeof startup;
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = null_handle;
        startup.StartupInfo.hStdOutput = log_handle;
        startup.StartupInfo.hStdError = log_handle;
        /* Inherit only the log and null handles: inheriting
           the client's stdout pipe would keep the client's
           caller waiting for end-of-file until the daemon
           exits. */
        inherited[0] = null_handle;
        inherited[1] = log_handle;
        InitializeProcThreadAttributeList(NULL, 1, 0,
                                          &attribute_size);
        attributes = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(
            attribute_size);
        if (attributes != NULL &&
            InitializeProcThreadAttributeList(
                attributes, 1, 0, &attribute_size) &&
            UpdateProcThreadAttribute(
                attributes, 0,
                PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                sizeof inherited, NULL, NULL)) {
            startup.lpAttributeList = attributes;
        }
        memset(&process, 0, sizeof process);
        ok = CreateProcessA(
                 executable, command, NULL, NULL, TRUE,
                 DETACHED_PROCESS |
                     CREATE_NEW_PROCESS_GROUP |
                     (startup.lpAttributeList != NULL
                          ? EXTENDED_STARTUPINFO_PRESENT
                          : 0),
                 NULL, paths->root,
                 (STARTUPINFOA *)&startup, &process) != 0;
        if (attributes != NULL) {
            DeleteProcThreadAttributeList(attributes);
            free(attributes);
        }
        if (ok) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
        }
        if (log_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(log_handle);
        }
        if (null_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(null_handle);
        }
        free(command);
        return ok;
    }
#else
    {
        pid_t pid = fork();
        if (pid < 0) return 0;
        if (pid > 0) {
            int status;
            while (waitpid(pid, &status, 0) < 0) {
                if (errno != EINTR) break;
            }
            return 1;
        }
        if (setsid() < 0) _exit(127);
        pid = fork();
        if (pid < 0) _exit(127);
        if (pid > 0) _exit(0);
        {
            int null_fd = open("/dev/null", O_RDONLY);
            int log_fd = open(paths->log_path,
                              O_WRONLY | O_CREAT | O_APPEND,
                              0600);
            if (null_fd >= 0) {
                dup2(null_fd, STDIN_FILENO);
            }
            if (log_fd >= 0) {
                dup2(log_fd, STDOUT_FILENO);
                dup2(log_fd, STDERR_FILENO);
            }
            if (chdir(paths->root) != 0) _exit(127);
            execl(executable, executable, "daemon", "serve",
                  "--root", paths->root, "--idle-seconds",
                  idle_text, (char *)NULL);
            _exit(127);
        }
    }
#endif
}

static int state_matches(const FreyaDaemonState *state,
                         const char *executable) {
    return strcmp(state->version, freya_daemon_version()) ==
               0 &&
           strcmp(state->executable, executable) == 0;
}

/* Waits for a starting daemon to publish state and answer
   a ping. */
static int wait_ready(const FreyaDaemonPaths *paths,
                      const char *executable,
                      FreyaDaemonState *state_out,
                      int timeout_ms) {
    int waited = 0;
    while (waited <= timeout_ms) {
        FreyaDaemonState state;
        if (freya_daemon_read_state(paths, &state)) {
            if (state_matches(&state, executable) &&
                ping_daemon(&state, NULL)) {
                *state_out = state;
                return 1;
            }
            freya_daemon_state_free(&state);
        }
        sleep_ms(50);
        waited += 50;
    }
    return 0;
}

static int wait_lock_free(const FreyaDaemonPaths *paths,
                          int timeout_ms) {
    int waited = 0;
    while (waited <= timeout_ms) {
        if (!freya_daemon_lock_is_held(paths)) return 1;
        sleep_ms(50);
        waited += 50;
    }
    return 0;
}

/* Ensures a daemon of this exact freya binary serves the
   project, replacing stale state and other-version
   daemons. Returns 1 with the state to talk to. */
static int ensure_daemon(const FreyaDaemonPaths *paths,
                         const char *executable,
                         int idle_seconds,
                         FreyaDaemonState *state_out) {
    int attempt;
    if (!freya_build_make_directories(paths->state_dir)) {
        fprintf(stderr,
                "freya build: error[E1105]: cannot create the build "
                "daemon state directory '%s'\n",
                paths->state_dir);
        return 0;
    }
    for (attempt = 0; attempt < 3; attempt++) {
        FreyaDaemonState state;
        if (freya_daemon_read_state(paths, &state)) {
            if (state_matches(&state, executable)) {
                if (ping_daemon(&state, NULL)) {
                    *state_out = state;
                    return 1;
                }
                if (freya_daemon_lock_is_held(paths)) {
                    /* Starting, or hung. Give a starting
                       daemon a moment, then say so rather
                       than killing a process we cannot
                       identify. */
                    freya_daemon_state_free(&state);
                    if (wait_ready(paths, executable,
                                   state_out, 3000)) {
                        return 1;
                    }
                    fprintf(stderr,
                            "freya build: error[E1105]: the build daemon "
                            "for '%s' is not responding; "
                            "stop it with 'freya daemon "
                            "stop' or remove '%s'\n",
                            paths->root, paths->state_dir);
                    return 0;
                }
                /* Stale state: the daemon died without
                   cleaning up. Replace it. */
                freya_daemon_remove_state(paths, state.token);
                freya_daemon_state_free(&state);
            } else {
                /* A daemon from another freya binary: stop
                   it cleanly so this binary's analysis and
                   graph cache serve the build. */
                if (ping_daemon(&state, NULL)) {
                    FreyaDaemonMessage response;
                    send_request(&state, "stop", NULL, 0, NULL,
                                 0, 0, 0, NULL, &response);
                    freya_daemon_message_free(&response);
                    if (!wait_lock_free(paths, 10000)) {
                        fprintf(stderr,
                                "freya build: error[E1105]: the build "
                                "daemon for '%s' did not "
                                "stop\n",
                                paths->root);
                        freya_daemon_state_free(&state);
                        return 0;
                    }
                } else if (freya_daemon_lock_is_held(paths)) {
                    fprintf(stderr,
                            "freya build: error[E1105]: a build daemon "
                            "from another freya version "
                            "serves '%s' and is not "
                            "responding; stop it before "
                            "building\n",
                            paths->root);
                    freya_daemon_state_free(&state);
                    return 0;
                }
                freya_daemon_remove_state(paths, state.token);
                freya_daemon_state_free(&state);
            }
        } else if (freya_daemon_lock_is_held(paths)) {
            /* Another client is starting the daemon. */
            if (wait_ready(paths, executable, state_out,
                           10000)) {
                return 1;
            }
            continue;
        }
        if (!spawn_daemon(paths, executable, idle_seconds)) {
            fprintf(stderr,
                    "freya build: error[E1105]: cannot start the build "
                    "daemon for '%s'\n",
                    paths->root);
            return 0;
        }
        if (wait_ready(paths, executable, state_out, 10000)) {
            return 1;
        }
        if (!freya_daemon_lock_is_held(paths)) {
            fprintf(stderr,
                    "freya build: error[E1105]: the build daemon for '%s' "
                    "failed to start; see '%s'\n",
                    paths->root, paths->log_path);
            return 0;
        }
    }
    fprintf(stderr,
            "freya build: error[E1105]: the build daemon for '%s' did not "
            "become ready\n",
            paths->root);
    return 0;
}

int freya_daemon_route_build(
    const FreyaBuildCliOptions *options) {
    const char *build_file =
        options->file == NULL ? "build.frey" : options->file;
    FreyaDaemonPaths paths;
    FreyaDaemonState state;
    FreyaDaemonMessage response;
    char *executable;
    char *cwd;
    int status;
    int idle_seconds = options->daemon_idle_seconds > 0
                           ? options->daemon_idle_seconds
                           : FREYA_DAEMON_DEFAULT_IDLE_SECONDS;
    if (!freya_daemon_paths_for_build_file(build_file,
                                           &paths)) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        return 2;
    }
    executable = freya_daemon_own_executable(
        options->argc > 0 ? options->argv[0] : NULL);
    if (executable == NULL) {
        fprintf(stderr,
                "freya build: error[E1105]: cannot locate the running "
                "freya executable to start the build "
                "daemon\n");
        freya_daemon_paths_free(&paths);
        return 2;
    }
    if (!ensure_daemon(&paths, executable, idle_seconds,
                       &state)) {
        free(executable);
        freya_daemon_paths_free(&paths);
        return 2;
    }
    cwd = current_directory();
    {
        int output_error = 0;
        int sent = send_request(&state, "build", cwd,
                                options->argc,
                                options->argv, 1, 0, 1,
                                &output_error, &response);
        if (!sent) {
            /* The daemon may have exited between the ping
               and the request (idle shutdown). One retry
               through a fresh daemon is safe only when the
               request was never dispatched; a dropped
               response is not retried, because the build
               may have run. The send path cannot
               distinguish the two here, so report instead
               of guessing. Any output already streamed
               stays streamed. */
            fprintf(stderr,
                    "freya build: error[E1105]: the build daemon "
                    "for '%s' stopped responding; the "
                    "build may not have run\n",
                    paths.root);
            free(cwd);
            freya_daemon_state_free(&state);
            free(executable);
            freya_daemon_paths_free(&paths);
            return 2;
        }
        /* Output produced before streaming could start
           (for example a working directory the daemon
           cannot enter) rides in the final response. */
        if (response.lengths[3] > 0 &&
            fwrite(response.fields[3], 1,
                   response.lengths[3], stdout) !=
                response.lengths[3]) {
            output_error = 1;
        }
        fflush(stdout);
        if (response.lengths[4] > 0 &&
            fwrite(response.fields[4], 1,
                   response.lengths[4], stderr) !=
                response.lengths[4]) {
            output_error = 1;
        }
        fflush(stderr);
        if (strcmp(response.fields[1], "disabled") == 0) {
            /* The daemon shuts down after draining its
               queue; wait for its lock so the local build
               that follows (and any status check after it)
               never races a daemon that is still
               exiting. */
            wait_lock_free(&paths, 10000);
            status = FREYA_DAEMON_DISABLED_STATUS;
        } else if (strcmp(response.fields[1], "ok") == 0) {
            status = atoi(response.fields[2]);
            if (status < 0 || status > 125) status = 2;
        } else {
            fprintf(stderr,
                    "freya build: error[E1105]: the build daemon "
                    "for '%s' reported an error\n",
                    paths.root);
            status = 2;
        }
        if (output_error) {
            /* The build ran and its output streamed, but
               this process could not write all of it. Say
               so instead of reporting a clean build whose
               diagnostics were lost; a disabled response
               still reruns locally. */
            fprintf(stderr,
                    "freya build: error[E1105]: could not write "
                    "all build output from the build "
                    "daemon for '%s'\n",
                    paths.root);
            if (status == 0) status = 2;
        }
    }
    freya_daemon_message_free(&response);
    free(cwd);
    freya_daemon_state_free(&state);
    free(executable);
    freya_daemon_paths_free(&paths);
    return status;
}

static int daemon_status_or_stop(const char *build_file,
                                 int stop) {
    FreyaDaemonPaths paths;
    FreyaDaemonState state;
    long pid = 0;
    if (!freya_daemon_paths_for_build_file(build_file,
                                           &paths)) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        return 2;
    }
    if (!freya_daemon_read_state(&paths, &state) ||
        !ping_daemon(&state, &pid)) {
        if (freya_daemon_lock_is_held(&paths)) {
            printf("build daemon for %s is not responding\n",
                   paths.root);
            freya_daemon_state_free(&state);
            freya_daemon_paths_free(&paths);
            return 1;
        }
        /* Absent or stale state: clean it so the next
           build starts fresh. */
        freya_daemon_remove_state(&paths, NULL);
        printf("no build daemon running for %s\n", paths.root);
        freya_daemon_state_free(&state);
        freya_daemon_paths_free(&paths);
        return stop ? 0 : 1;
    }
    if (!stop) {
        printf("build daemon running for %s (pid %ld)\n",
               paths.root, pid);
        freya_daemon_state_free(&state);
        freya_daemon_paths_free(&paths);
        return 0;
    }
    {
        FreyaDaemonMessage response;
        int replied = send_request(&state, "stop", NULL, 0,
                                   NULL, 0, 0, 0, NULL,
                                   &response);
        freya_daemon_message_free(&response);
        if (!replied || !wait_lock_free(&paths, 10000)) {
            fprintf(stderr,
                    "freya daemon: error[E1105]: the build daemon for "
                    "'%s' did not stop\n",
                    paths.root);
            freya_daemon_state_free(&state);
            freya_daemon_paths_free(&paths);
            return 2;
        }
    }
    printf("build daemon stopped for %s\n", paths.root);
    freya_daemon_state_free(&state);
    freya_daemon_paths_free(&paths);
    return 0;
}

int freya_daemon_command(int argc, char **argv) {
    const char *build_file = "build.frey";
    const char *root = NULL;
    int idle_seconds = FREYA_DAEMON_DEFAULT_IDLE_SECONDS;
    int i;
    if (argc < 3) {
        fputs("freya daemon: error[E1902]: expected "
              "'stop' or 'status'\n", stderr);
        freya_cli_print_command_usage(stderr, "daemon");
        return 2;
    }
    if (strcmp(argv[2], "serve") == 0) {
        for (i = 3; i < argc; i++) {
            const char *value = NULL;
            int is_root = 0;
            if (strcmp(argv[i], "--root") == 0 ||
                strcmp(argv[i], "--idle-seconds") == 0) {
                is_root = strcmp(argv[i], "--root") == 0;
                if (i + 1 >= argc) {
                    fprintf(stderr,
                            "freya daemon serve: "
                            "error[E1902]: %s expects a "
                            "value\n", argv[i]);
                    return 2;
                }
                value = argv[++i];
            } else if (strncmp(argv[i], "--root=", 7) == 0) {
                is_root = 1;
                value = argv[i] + 7;
            } else if (strncmp(argv[i],
                               "--idle-seconds=", 15) == 0) {
                value = argv[i] + 15;
            } else {
                fprintf(stderr,
                        "freya daemon serve: error[E1902]: unknown "
                        "option '%s'\n",
                        argv[i]);
                return 2;
            }
            if (is_root) {
                root = value;
            } else {
                char *end = NULL;
                long idle = strtol(value, &end, 10);
                if (end == value || *end != '\0' ||
                    idle < 1 || idle > 86400) {
                    fprintf(stderr,
                            "freya daemon serve: "
                            "error[E1902]: --idle-seconds "
                            "expects an integer in "
                            "1..86400, found '%s'\n", value);
                    return 2;
                }
                idle_seconds = (int)idle;
            }
        }
        if (root == NULL || idle_seconds < 1 ||
            idle_seconds > 86400) {
            fputs("freya daemon serve: error[E1902]: --root <dir> and an "
                  "idle timeout of 1..86400 seconds are "
                  "expected; the daemon is normally started "
                  "by 'freya build'\n",
                  stderr);
            return 2;
        }
        return freya_daemon_serve(root, idle_seconds,
                                  argv[0]);
    }
    if (strcmp(argv[2], "stop") != 0 &&
        strcmp(argv[2], "status") != 0) {
        fprintf(stderr,
                "freya daemon: error[E1902]: unknown command '%s'; "
                "supported commands are 'stop' and "
                "'status'\n",
                argv[2]);
        freya_cli_print_command_usage(stderr, "daemon");
        return 2;
    }
    for (i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--file") == 0 && i + 1 >= argc) {
            fprintf(stderr,
                    "freya daemon %s: error[E1902]: "
                    "--file expects a value\n", argv[2]);
            freya_cli_print_command_usage(stderr,
                                          "daemon");
            return 2;
        } else if (strcmp(argv[i], "--file") == 0) {
            build_file = argv[++i];
        } else if (strncmp(argv[i], "--file=", 7) == 0) {
            build_file = argv[i] + 7;
        } else {
            fprintf(stderr,
                    "freya daemon %s: error[E1902]: unknown option '%s'\n",
                    argv[2], argv[i]);
            freya_cli_print_command_usage(stderr, "daemon");
            return 2;
        }
    }
    return daemon_status_or_stop(
        build_file, strcmp(argv[2], "stop") == 0);
}
