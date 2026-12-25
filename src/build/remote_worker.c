#if !defined(_WIN32) && !defined(__FreeBSD__)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif

#include "build/declared_internal.h"
#include "build/remote_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#if defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/types.h>
#endif
#endif

#include "freya/cpp_support.h"

/* The remote execution worker command: "freya
   build-worker --listen <host:port> [--auth-env
   <name>]". Binds exactly the declared address and
   serves one action at a time through
   remote_worker_action.c, which stages the declared
   inputs in a fresh sandbox, runs the explicit argv
   with the declared environment and no shell, and
   returns only the declared outputs. A request that
   fails validation is refused with a reason, and the
   client falls back to local execution.
   A worker executes the argv it is handed: that is
   its purpose, and it is also why the listen address
   is explicit, why there is no discovery, and why
   --auth-env exists. Listening beyond loopback
   without an auth token is refused at startup, not
   warned about: there is no flag to serve
   unauthenticated argv execution to a network.
   Loopback without a token stays available for local
   use, where any local process is already inside the
   boundary. The protocol carries no transport
   encryption in this version, so even with a token
   the worker belongs on a trusted network or behind
   a tunnel. */

static const char *worker_token;

int freya_build_worker_command(int argc, char **argv) {
    const char *listen_address = NULL;
    const char *auth_env = NULL;
    char host[256];
    int port = 0;
    int bound_port = 0;
    char error[256];
    FreyaRemoteSocket listener;
    int i;
    for (i = 2; i < argc; i++) {
        const char *arg = argv[i];
        const char *value = NULL;
        if (strcmp(arg, "--help") == 0 ||
            strcmp(arg, "-h") == 0) {
            fputs("usage: freya build-worker --listen "
                  "<host:port> [--auth-env <name>]\n\n"
                  "Serve remote build actions on the "
                  "named address. --auth-env names an "
                  "environment variable holding the "
                  "shared auth token; a non-loopback "
                  "address requires it.\n", stdout);
            return 0;
        }
        if (strcmp(arg, "--listen") == 0 ||
            strcmp(arg, "--auth-env") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr,
                        "freya build-worker: "
                        "error[E1902]: %s expects a value\n",
                        arg);
                return 2;
            }
            value = argv[++i];
        } else if (strncmp(arg, "--listen=", 9) == 0) {
            value = arg + 9;
            arg = "--listen";
        } else if (strncmp(arg, "--auth-env=", 11) == 0) {
            value = arg + 11;
            arg = "--auth-env";
        } else {
            fprintf(stderr,
                    "freya build-worker: error[E1902]: "
                    "unknown option '%s'; usage: freya "
                    "build-worker --listen <host:port> "
                    "[--auth-env <name>]\n",
                    arg);
            return 2;
        }
        if (strcmp(arg, "--listen") == 0) {
            if (listen_address != NULL) {
                fputs("freya build-worker: error[E1902]: "
                      "--listen is declared twice\n",
                      stderr);
                return 2;
            }
            listen_address = value;
        } else {
            if (auth_env != NULL) {
                fputs("freya build-worker: error[E1902]: "
                      "--auth-env is declared twice\n",
                      stderr);
                return 2;
            }
            auth_env = value;
        }
    }
    if (listen_address == NULL) {
        fputs("freya build-worker: error[E1902]: --listen "
              "<host:port> is required; a worker binds "
              "only the address it is told to\n"
              "usage: freya build-worker --listen "
              "<host:port> [--auth-env <name>]\n",
              stderr);
        return 2;
    }
    if (!freya_remote_worker_parse(listen_address, 1, host,
                                   sizeof host, &port, error,
                                   sizeof error)) {
        fprintf(stderr,
                "freya build-worker: error[E1101]: %s\n",
                error);
        return 2;
    }
    if (auth_env != NULL) {
        const char *at;
        if (!freya_remote_auth_env_name_valid(auth_env)) {
            fprintf(stderr,
                    "freya build-worker: error[E1101]: "
                    "auth environment variable name '%s' "
                    "is not a valid variable name\n",
                    auth_env);
            return 2;
        }
        worker_token = getenv(auth_env);
        if (worker_token == NULL || worker_token[0] == '\0') {
            fprintf(stderr,
                    "freya build-worker: error[E1101]: "
                    "auth environment variable %s is not "
                    "set\n",
                    auth_env);
            return 2;
        }
        for (at = worker_token; *at != '\0'; at++) {
            unsigned char c = (unsigned char)*at;
            if (c <= 0x20 || c == 0x7f) {
                fputs("freya build-worker: error[E1101]: "
                      "the auth token contains whitespace "
                      "or control bytes\n",
                      stderr);
                return 2;
            }
        }
        if (strlen(worker_token) >
            FREYA_REMOTE_MAX_AUTH_FIELD) {
            fprintf(stderr,
                    "freya build-worker: error[E1101]: "
                    "the auth token is longer than %u "
                    "bytes, the pre-auth frame bound\n",
                    FREYA_REMOTE_MAX_AUTH_FIELD);
            return 2;
        }
    }
    if (!freya_remote_worker_listen_allowed(
            host, worker_token != NULL)) {
        fprintf(stderr,
                "freya build-worker: error[E1101]: "
                "refusing to listen on %s without "
                "authentication: a worker executes the "
                "argv it is handed, so a non-loopback "
                "address requires --auth-env <name>; "
                "listen on loopback (127.0.0.1, ::1, or "
                "localhost) for unauthenticated local "
                "use, or tunnel the connection and keep "
                "the worker on loopback\n",
                listen_address);
        return 2;
    }
    listener = freya_remote_listen(host, port, &bound_port,
                                   error, sizeof error);
    if (listener == FREYA_REMOTE_INVALID_SOCKET) {
        fprintf(stderr,
                "freya build-worker: error[E1101]: cannot "
                "listen on %s: %s\n",
                listen_address, error);
        return 2;
    }
    if (strchr(host, ':') != NULL) {
        printf("freya build-worker: listening on [%s]:%d\n",
               host, bound_port);
    } else {
        printf("freya build-worker: listening on %s:%d\n",
               host, bound_port);
    }
    fflush(stdout);
    if (!freya_remote_host_is_loopback(host)) {
        fputs("freya build-worker: warning: listening "
              "beyond loopback; the auth token travels "
              "in plaintext, so keep the worker on a "
              "trusted network or tunnel it\n",
              stderr);
        fflush(stderr);
    } else if (worker_token == NULL) {
        fputs("freya build-worker: warning: "
              "unauthenticated on loopback; any local "
              "process can hand this worker argv to "
              "execute, so declare --auth-env if that "
              "is not intended\n",
              stderr);
        fflush(stderr);
    }
    for (;;) {
        FreyaRemoteSocket connection =
            freya_remote_accept(listener);
        if (connection == FREYA_REMOTE_INVALID_SOCKET) {
            /* A transient accept failure (descriptor
               exhaustion) must not spin the loop. */
#if defined(_WIN32)
            Sleep(10);
#else
            struct timespec pause = {0, 10 * 1000 * 1000};
            nanosleep(&pause, NULL);
#endif
            continue;
        }
        freya_remote_worker_handle(
            connection, argc > 0 ? argv[0] : "freya",
            worker_token);
        freya_remote_socket_close(connection);
    }
}
