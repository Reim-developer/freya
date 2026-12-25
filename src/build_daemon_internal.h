#ifndef FREYA_BUILD_DAEMON_INTERNAL_H
#define FREYA_BUILD_DAEMON_INTERNAL_H

#include <stddef.h>

#include "build_cli_internal.h"

/* The per-project build daemon, split by responsibility:
     build_daemon_common.c  state directory, lock, token,
                            socket and framing primitives
     build_daemon.c         the client: ensure, route,
                            status, and stop
     build_daemon_server.c  the persistent server: accept
                            loop, build worker, output
                            streamed to the client as the
                            build produces it, and the
                            prepared-graph cache
   One daemon serves one project root. It listens on
   loopback TCP with an ephemeral port and a random token
   recorded in <root>/.freya-daemon/state (mode 0600 where
   the platform has modes); a client must present the token,
   so another local process cannot issue builds through it.
   Authentication is a small first frame (magic, token)
   validated under a total deadline before the request
   body is read; the daemon answers auth-ok and only
   then does the client send the body (command, version,
   cwd, argv, environment), so an unauthenticated local
   peer can neither make the daemon buffer a 256 MiB
   request nor occupy its accept loop with a slow drip.
   Responses keep the magic-first shape they always had.
   The daemon exits after an idle period, on
   "freya daemon stop", or when the project stops declaring
   daemon mode. */

#define FREYA_DAEMON_DEFAULT_IDLE_SECONDS 600
#define FREYA_DAEMON_MAGIC "freya-daemon-v1"
/* The pre-auth frame: the token is 64 hex characters,
   so the field and message caps stay tiny and the
   whole frame must arrive within the deadline,
   counted from accept, not per recv. */
#define FREYA_DAEMON_MAX_AUTH_FIELD 1024
#define FREYA_DAEMON_MAX_AUTH_MESSAGE 4096
#define FREYA_DAEMON_AUTH_DEADLINE_MS 10000
/* Returned by the serving build path when the current
   graph no longer declares daemon mode and the client did
   not force it: the client reruns locally and the daemon
   shuts down. Never a process exit status. */
#define FREYA_DAEMON_DISABLED_STATUS 100

typedef struct {
    char *root;       /* absolute project root */
    char *build_file; /* absolute build file path */
    char *state_dir;  /* <root>/.freya-daemon */
    char *state_path; /* <state_dir>/state */
    char *lock_path;  /* <state_dir>/lock */
    char *log_path;   /* <state_dir>/log */
} FreyaDaemonPaths;

typedef struct {
    int port;
    long pid;
    char *token;
    char *version;
    char *executable;
} FreyaDaemonState;

/* One protocol message: length-prefixed fields. */
typedef struct {
    char **fields;
    size_t *lengths;
    size_t count;
    size_t capacity;
} FreyaDaemonMessage;

#if defined(_WIN32)
typedef unsigned long long FreyaDaemonSocket;
#define FREYA_DAEMON_INVALID_SOCKET (~(FreyaDaemonSocket)0)
#else
typedef int FreyaDaemonSocket;
#define FREYA_DAEMON_INVALID_SOCKET (-1)
#endif

/* Paths for the project holding build_file (relative to
   the working directory, or absolute). Returns 1 on
   success. Release with freya_daemon_paths_free. */
int freya_daemon_paths_for_build_file(const char *build_file,
                                      FreyaDaemonPaths *paths);
void freya_daemon_paths_free(FreyaDaemonPaths *paths);

/* Absolute path of the running freya executable,
   malloc-owned, or NULL when it cannot be determined. */
char *freya_daemon_own_executable(const char *argv0);
const char *freya_daemon_version(void);

/* Reads and parses the state file. Returns 1 with a valid
   state (release with freya_daemon_state_free), 0 when the
   file is absent or malformed (a stale or planted file is
   not an error by itself). */
int freya_daemon_read_state(const FreyaDaemonPaths *paths,
                            FreyaDaemonState *state);
void freya_daemon_state_free(FreyaDaemonState *state);
/* Publishes the state file atomically with owner-only
   permissions where the platform supports them. */
int freya_daemon_write_state(const FreyaDaemonPaths *paths,
                             const FreyaDaemonState *state);
/* Removes the state file only when it still carries the
   given token, so a departing daemon never deletes its
   successor's state. */
void freya_daemon_remove_state(const FreyaDaemonPaths *paths,
                               const char *token);

/* The daemon lock: held for the daemon's lifetime, released
   by the operating system when it dies, so a held lock is
   proof a daemon is starting or running and a free lock
   with a state file is proof the state is stale. The
   handle is an OS file handle cast through void*. */
void *freya_daemon_lock_try(const FreyaDaemonPaths *paths,
                            int *held_by_other);
void freya_daemon_lock_release(void *lock);
int freya_daemon_lock_is_held(const FreyaDaemonPaths *paths);

/* Random token, 64 hex characters, malloc-owned. */
char *freya_daemon_new_token(void);

int freya_daemon_socket_init(void);
FreyaDaemonSocket freya_daemon_listen(int *port_out);
FreyaDaemonSocket freya_daemon_connect(int port,
                                       int timeout_ms);
FreyaDaemonSocket freya_daemon_accept(
    FreyaDaemonSocket listener, int timeout_ms,
    int *timed_out);
void freya_daemon_socket_close(FreyaDaemonSocket socket);
void freya_daemon_socket_timeouts(FreyaDaemonSocket socket,
                                  int recv_ms, int send_ms);

int freya_daemon_message_add(FreyaDaemonMessage *message,
                             const char *data, size_t length);
int freya_daemon_message_add_text(FreyaDaemonMessage *message,
                                  const char *text);
void freya_daemon_message_free(FreyaDaemonMessage *message);
int freya_daemon_message_send(FreyaDaemonSocket socket,
                              const FreyaDaemonMessage *message);
int freya_daemon_message_recv(FreyaDaemonSocket socket,
                              FreyaDaemonMessage *message);
/* Receives one message under caller bounds instead of
   the protocol maxima (64 MiB field, 256 MiB total,
   200000 fields). deadline_ms > 0 is a total deadline
   for the whole message, enforced by shrinking the
   recv timeout to the time remaining before every
   recv, so a slow drip cannot stretch it. */
int freya_daemon_message_recv_bounded(
    FreyaDaemonSocket socket, FreyaDaemonMessage *message,
    size_t max_field, size_t max_message, size_t max_fields,
    int deadline_ms);
/* Server side of one connection: reads and validates
   the auth frame (magic, token) under the pre-auth
   caps and total deadline, answers auth-ok, then
   reads the request body under the protocol maxima
   with the historical 5-second per-recv timeouts.
   Returns 1 with the body fields (command first);
   returns 0 without reading the body when the auth
   frame is oversized, slow, malformed, or carries
   the wrong token. The deadline is a parameter so
   tests can exercise the drip bound without waiting
   out the production deadline. */
int freya_daemon_recv_authenticated(
    FreyaDaemonSocket socket, const char *token,
    int auth_deadline_ms, FreyaDaemonMessage *request);

/* Client entry points (build_daemon.c). */
int freya_daemon_command(int argc, char **argv);
/* Routes one declared build through the daemon, starting
   it when needed. Returns the build status, or
   FREYA_DAEMON_DISABLED_STATUS when the daemon reports the
   project no longer declares daemon mode. */
int freya_daemon_route_build(const FreyaBuildCliOptions *options);

/* Server entry points (build_daemon_server.c). */
int freya_daemon_serve(const char *root, int idle_seconds,
                       const char *argv0);
int freya_daemon_serving(void);
/* Prepared-graph cache, worker thread only: lookup clones
   the cached graph when its fingerprint still matches;
   store clones the prepared graph under its fingerprint. */
int freya_daemon_cache_lookup(const char *build_file_abs,
                              FreyaDeclaredGraph *graph_out);
void freya_daemon_cache_store(
    const char *build_file_abs,
    const FreyaDeclaredGraph *prepared_graph);

#endif
