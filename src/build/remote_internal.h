#ifndef FREYA_BUILD_REMOTE_INTERNAL_H
#define FREYA_BUILD_REMOTE_INTERNAL_H

#include <stddef.h>

#include "build/native_internal.h"

/* Remote execution wire protocol, shared by the client
   (remote_exec.c) and the worker (remote_worker.c).
   One TCP connection carries one action. Every message
   is a sequence of length-prefixed fields
   ("<length>\n<bytes>", ended by "-1\n"). Every bound
   below is enforced on both sides before allocation
   grows past it; a frame outside the bounds is
   rejected, never truncated into something plausible.

   Authentication comes first, in its own small message
   the worker validates before it reads or allocates
   anything for the action body:
     "freya-remote-exec", "1", token
   The auth message is capped at
   FREYA_REMOTE_MAX_AUTH_MESSAGE bytes and must arrive
   whole within FREYA_REMOTE_AUTH_DEADLINE_MS of the
   connection being accepted, so an unauthenticated
   peer cannot occupy the single-threaded worker with
   a large or slow-dripped frame. The worker answers
   "freya-remote-exec", "1", "auth-ok" (or an error
   response) and only then does the client send the
   body; a wrong or absent token is refused without
   the body being read at all.

   Body fields:
     action id, project root spelling, output
     directory spelling, program SHA-256 or "-",
     argv count, argv entries, env count, env entries,
     input count, then per input: staging path,
     original path spelling, SHA-256, mode, bytes;
     output count, then per output: staging path.
   A staging path is "root/<below>", "out/<below>", or
   "external/<below>": where the file lives inside the
   worker sandbox, mirroring the local hermetic
   sandbox. The worker rewrites root/output spellings
   in argv and env into its sandbox mirrors, exactly
   as the local sandbox does, and rewrites an external
   input's original spelling to its staged path.

   Response fields:
     "freya-remote-exec", "1", "ok" or "error";
     error: one message field;
     ok: status, log bytes, worker sandbox spelling,
     output count, then per output: staging path,
     SHA-256, mode, bytes. Outputs return only on
     status 0, and only the declared set: the client
     rejects any other staging path, including one
     that escapes the tree, and falls back to local
     execution with a diagnostic. */

#define FREYA_REMOTE_MAGIC "freya-remote-exec"
#define FREYA_REMOTE_VERSION "1"
/* One field (one input or output file, the log) and
   one whole message. An action past these bounds runs
   locally with a diagnostic; it is never split. */
#define FREYA_REMOTE_MAX_FIELD (256u * 1024u * 1024u)
#define FREYA_REMOTE_MAX_MESSAGE (512u * 1024u * 1024u)
#define FREYA_REMOTE_MAX_FIELDS 200000u
#define FREYA_REMOTE_MAX_LOG (4u * 1024u * 1024u)
/* The pre-auth frame: one field (the token) and the
   whole auth message stay tiny, and the whole frame
   must arrive within the deadline, counted from
   accept, not per recv. A token longer than the field
   bound is refused at worker start and by the client
   before connecting. */
#define FREYA_REMOTE_MAX_AUTH_FIELD 4096u
#define FREYA_REMOTE_MAX_AUTH_MESSAGE 8192u
#define FREYA_REMOTE_AUTH_DEADLINE_MS 10000

typedef struct {
    char **fields;
    size_t *lengths;
    size_t count;
    size_t capacity;
    size_t total;
} FreyaRemoteMessage;

#if defined(_WIN32)
typedef unsigned long long FreyaRemoteSocket;
#define FREYA_REMOTE_INVALID_SOCKET (~(FreyaRemoteSocket)0)
#else
typedef int FreyaRemoteSocket;
#define FREYA_REMOTE_INVALID_SOCKET (-1)
#endif

int freya_remote_message_add(FreyaRemoteMessage *message,
                             const void *data, size_t length);
int freya_remote_message_add_text(FreyaRemoteMessage *message,
                                  const char *text);
void freya_remote_message_free(FreyaRemoteMessage *message);
/* Field as text, or NULL when absent or carrying a NUL
   byte (text fields never legitimately do). */
const char *freya_remote_message_text(
    const FreyaRemoteMessage *message, size_t at);
/* Decimal count field in [0, max], or -1. */
long freya_remote_message_count(
    const FreyaRemoteMessage *message, size_t at, long max);

int freya_remote_socket_init(void);
void freya_remote_socket_close(FreyaRemoteSocket socket);
void freya_remote_socket_timeouts(FreyaRemoteSocket socket,
                                  int recv_ms, int send_ms);
/* Connects to a declared host:port with a bounded
   connect. On failure returns the invalid socket and
   writes a one-line reason (no credentials) to error. */
FreyaRemoteSocket freya_remote_connect(const char *host,
                                       int port,
                                       int timeout_ms,
                                       char *error,
                                       size_t error_capacity);
/* Listens on exactly the declared address; port 0 is
   ephemeral and the bound port is reported. */
FreyaRemoteSocket freya_remote_listen(const char *host, int port,
                                      int *port_out,
                                      char *error,
                                      size_t error_capacity);
FreyaRemoteSocket freya_remote_accept(FreyaRemoteSocket listener);

int freya_remote_message_send(FreyaRemoteSocket socket,
                              const FreyaRemoteMessage *message);
/* Receives one bounded message. Returns 1 on success;
   on failure returns 0 and writes the reason (closed,
   oversized frame, malformed header, timeout) to
   error when given. */
int freya_remote_message_recv(FreyaRemoteSocket socket,
                              FreyaRemoteMessage *message,
                              char *error,
                              size_t error_capacity);
/* Receives one message under caller bounds instead of
   the protocol maxima. deadline_ms > 0 is a total
   deadline for the whole message, enforced by
   shrinking the recv timeout to the time remaining
   before every recv, so a slow drip cannot stretch
   it; deadline_ms <= 0 leaves the socket timeouts as
   set. This is the pre-auth receive: nothing past
   max_message is ever allocated for an
   unauthenticated peer. */
int freya_remote_message_recv_bounded(
    FreyaRemoteSocket socket, FreyaRemoteMessage *message,
    size_t max_field, size_t max_message, size_t max_fields,
    int deadline_ms, char *error, size_t error_capacity);

/* A staging path the worker may write and the client
   may accept back: root/, out/, or external/ plus a
   normalized relative path with no empty, ".", or
   ".." component, no backslash, no drive colon, no
   control byte. */
int freya_remote_staging_path_valid(const char *path);

/* The part of path below prefix ("" for prefix itself),
   or NULL when path is not prefix or under it. The
   pointer borrows path. Separator-insensitive, and
   case-insensitive on Windows, like the sandbox. */
const char *freya_remote_path_below(const char *path,
                                    const char *prefix);

/* Prefix replacement over one token: occurrences of
   from[0] become to[0], then from[1] become to[1] in
   the same single pass, only at a path boundary (the
   next byte is a separator or the end). Replacements
   are never rescanned. Malloc-owned. This is the
   sandbox rewrite, shared so a remote action sees the
   same argv spellings a local hermetic action sees. */
char *freya_remote_rewrite_token(const char *token,
                                 const char *const from[2],
                                 const char *const to[2]);

/* Staging path mirroring an absolute external input
   under external/, or NULL when it cannot be staged.
   Malloc-owned. */
char *freya_remote_external_staging(const char *path);

/* SHA-256 hex of a file, malloc-owned, or NULL when it
   cannot be read as a regular file. */
char *freya_remote_hash_file(const char *path);

/* Client dispatch (remote_exec.c). Configure records
   the declared worker for one native build (NULL
   clears it); try executes one hermetic batch item on
   the worker when configured. Returns 1 when the item
   ran remotely (status, log, and declared outputs are
   settled), 0 when it must run locally. Diagnostics
   for every fallback are printed here, naming the
   worker and the reason, once per build per class;
   after a transport or protocol failure the worker is
   not contacted again in this build. */
void freya_remote_exec_configure(const char *address,
                                 const char *auth_env);
int freya_remote_exec_configured(void);
int freya_remote_exec_try(FreyaBatchItem *item);

/* remote_worker_action.c: serves one action request
   on an accepted connection. worker_token is the
   shared token the worker was started with, or NULL
   when it requires none. The deadline form takes the
   total pre-auth deadline explicitly so tests can
   exercise the slow-drip bound without waiting out
   the production deadline; the plain form passes
   FREYA_REMOTE_AUTH_DEADLINE_MS. */
void freya_remote_worker_handle(
    FreyaRemoteSocket socket_handle, const char *argv0,
    const char *worker_token);
void freya_remote_worker_handle_with_deadline(
    FreyaRemoteSocket socket_handle, const char *argv0,
    const char *worker_token, int auth_deadline_ms);

/* remote_worker.c listen policy: a worker executes
   the argv it is handed, so it may listen without an
   auth token only on loopback. A non-loopback listen
   address requires --auth-env; there is no flag to
   serve unauthenticated beyond loopback. */
int freya_remote_worker_listen_allowed(const char *host,
                                       int has_token);

/* native_batch.c: runs one already-prepared item
   (effective argv/env/cwd settled, sandbox_dir naming
   its staging tree) with the same spawn, log capture,
   and confinement as a local hermetic action, without
   preparing or collecting a sandbox. */
int freya_native_run_one(FreyaBatchItem *item);

/* native_sandbox.c: removes a file or tree; a missing
   path counts as removed. */
int freya_build_remove_tree(const char *path);

#endif
