#ifndef FREYA_COMMAND_INTERNAL_H
#define FREYA_COMMAND_INTERNAL_H

#include "freya/cpp_support.h"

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
 *                     declared in include/freya/cpp_support.h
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

extern Child freya_cmd_children[FREYA_CHILD_TABLE_SIZE];

int freya_cmd_capture_append(Capture *capture, const char *data,
                             size_t length);
char *freya_cmd_duplicate_range(const char *text, size_t length);
char *freya_cmd_duplicate_text(const char *text);
char *freya_cmd_error_format(const char *what, const char *detail);
char *freya_cmd_os_error_text(const char *what);

int freya_cmd_env_list_set(EnvList *list, const char *entry);
void freya_cmd_env_list_remove(EnvList *list, const char *name);
void freya_cmd_env_list_free(EnvList *list);
const char *freya_cmd_env_list_get(const EnvList *list,
                                   const char *name);
/* Builds the effective environment. Returns 0 on allocation
   failure or a malformed override (no '=' or an empty
   name). */
int freya_cmd_env_build(const FreyaCommandSpec *spec, EnvList *out);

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
#else
int freya_cmd_posix_spawn(const FreyaCommandSpec *spec,
                          Child *child, char **error_out);
int freya_cmd_posix_wait(Child *child, int64_t timeout_ms);
void freya_cmd_posix_kill(Child *child);
#endif

#endif
