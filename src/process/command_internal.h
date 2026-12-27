#ifndef FREYA_COMMAND_INTERNAL_H
#define FREYA_COMMAND_INTERNAL_H

#include "freya/support.h"

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <windows.h>
#endif

/* Child-process engine internals shared by the three
   translation units in src/process/:
 *
 *   command.c         capture buffers, environment assembly,
 *                     the child table, and the public surface
 *                     declared in include/freya/support.h
 *   command_posix.c   POSIX spawn, stdin/stdout/stderr pipe
 *                     driving with poll, reap and kill
 *   command_windows.c Windows spawn with reader/writer
 *                     threads, wait and kill
 *
 * The platform units expose one spawn/wait/kill triple each;
 * everything else here is the common state they operate on.
 * A child is a small integer handle into the table: a stale
 * handle is an error, never a crash, and distinct handles
 * may be waited on concurrently. The table lock is never
 * held across a blocking wait. */

#define FREYA_CHILD_TABLE_SIZE 64
#define FREYA_CAPTURE_LIMIT (64u * 1024u * 1024u)

/* One captured stream, bounded at FREYA_CAPTURE_LIMIT. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    int overflow;
} Capture;

/* One owned "NAME=value" list: the inherited environment
   (unless cleared) with removals dropped and overrides
   applied, last override winning. */
typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} EnvList;

typedef struct Child {
    int used;
    int waiting;
    int pipe_busy;
    int interactive;
    int stdin_closed;
    int out_eof;
    int err_eof;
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
    /* Guards out/err captures and the eof flags between the
       reader threads and an interactive read; zero is
       SRWLOCK_INIT, so the table memset re-arms it. */
    SRWLOCK buffer_lock;
    struct FreyaReaderArgs *out_args;
    struct FreyaReaderArgs *err_args;
#else
    int stdin_fd;
    int stdout_fd;
    int stderr_fd;
#endif
} Child;

extern Child freya_cmd_children[FREYA_CHILD_TABLE_SIZE];

int freya_cmd_capture_append(Capture *capture, const char *data,
                             size_t length);
/* Moves up to max_bytes from the front of the capture into a
   malloc'd buffer (length in length_out), shifting the rest
   down. NULL only on allocation failure. */
char *freya_cmd_capture_take(Capture *capture, size_t max_bytes,
                             size_t *length_out);
/* Buffer lock for the capture/eof pair: a real SRWLOCK on
   Windows, where reader threads append; a no-op on POSIX,
   where the reading thread itself drives both pipes. */
void freya_cmd_buffer_lock(Child *child);
void freya_cmd_buffer_unlock(Child *child);
char *freya_cmd_duplicate_range(const char *text, size_t length);
char *freya_cmd_duplicate_text(const char *text);
char *freya_cmd_error_format(const char *what, const char *detail);
char *freya_cmd_os_error_text(const char *what);
#if defined(_WIN32)
char *freya_cmd_os_error_code_text(const char *what, DWORD code);
#endif

int freya_cmd_env_list_set(EnvList *list, const char *entry);
void freya_cmd_env_list_remove(EnvList *list, const char *name);
void freya_cmd_env_list_free(EnvList *list);
const char *freya_cmd_env_list_get(const EnvList *list,
                                   const char *name);
/* Builds the effective environment. Returns 0 on allocation
   failure or a malformed override (no '=' or an empty
   name). */
int freya_cmd_env_build(const FreyaCommandSpec *spec, EnvList *out);
/* Resolves argv[0] against the effective PATH in env, as
   Rust's Command does when the caller overrides PATH. A name
   with a path separator is used as given. Returns an owned
   path, or NULL when no PATH entry names an executable.
   Shared by the synchronous spawn and the async reactor
   spawn so both resolve identically. */
char *freya_cmd_resolve_program(const char *program,
                                const EnvList *env);

void freya_cmd_children_lock_acquire(void);
void freya_cmd_children_lock_release(void);
/* Resolves a handle to its table slot with the table lock
   held; the caller releases it. NULL for a stale handle. */
Child *freya_cmd_child_claim(int64_t handle);
int64_t freya_cmd_monotonic_ms(void);

#if defined(_WIN32)
int freya_cmd_windows_spawn(const FreyaCommandSpec *spec,
                            Child *child, char **error_out);
int freya_cmd_windows_wait(Child *child, int64_t timeout_ms);
void freya_cmd_windows_kill(Child *child);
int freya_cmd_windows_write_stdin(Child *child, const char *data,
                                  size_t length,
                                  int64_t timeout_ms,
                                  int64_t *written_out,
                                  char **error_out);
int freya_cmd_windows_read_pipe(Child *child, int stream,
                                int64_t max_bytes,
                                int64_t timeout_ms,
                                FreyaPipeRead *read_out);
void freya_cmd_windows_close_stdin(Child *child);
#else
int freya_cmd_posix_spawn(const FreyaCommandSpec *spec,
                          Child *child, char **error_out);
int freya_cmd_posix_wait(Child *child, int64_t timeout_ms);
void freya_cmd_posix_kill(Child *child);
int freya_cmd_posix_write_stdin(Child *child, const char *data,
                                size_t length, int64_t timeout_ms,
                                int64_t *written_out,
                                char **error_out);
int freya_cmd_posix_read_pipe(Child *child, int stream,
                              int64_t max_bytes,
                              int64_t timeout_ms,
                              FreyaPipeRead *read_out);
void freya_cmd_posix_close_stdin(Child *child);
#endif

#endif
