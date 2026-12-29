#define _POSIX_C_SOURCE 200809L

#include "vm/reactor_internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "process/command_internal.h"
#include "uv.h"
#include "vm/platform.h"

/* Async child processes: uv_spawn and uv_pipe on the VM
 * reactor (vm_process_async.c owns the primitive futures
 * and the Result semantics; this file owns the child).
 *
 * Ownership is unambiguous: libuv owns spawn, pipe, and
 * exit semantics, and this file is the thin explicit
 * wrapper that maps the std/process contract onto them.
 * The synchronous engine in src/process/ is unchanged and
 * keeps its process-wide table; an async child instead
 * lives on the reactor that spawned it, because its
 * handles may only be touched on that loop thread. Its
 * handle is a negative integer, distinct from every
 * synchronous handle, encoding a table slot and generation
 * so a stale copy naming a waited-on child is a Failure,
 * never an alias for the next child in the slot. An
 * operation from another VM fails with the loop-affinity
 * message instead of touching the handles off-thread; id
 * is the one read that works from anywhere, under the
 * table lock.
 *
 * Program resolution and environment assembly are the
 * shared synchronous ones (freya_cmd_resolve_program,
 * freya_cmd_env_build), so an overridden PATH, env_clear,
 * and the spawn-failure text match the synchronous forms.
 * Captured stdout and stderr drain into the same bounded
 * 64 MiB captures from the moment of spawn, whether or
 * not an operation is pending, so a child filling a pipe
 * cannot deadlock against a caller doing other work while
 * the loop is driven; past the bound the child is killed
 * and the wait or read reports the capture-limit Failure.
 * stdin_data feeds through one queued uv_write and then
 * closes; an interactive child keeps stdin open for
 * write_stdin_async, which writes in 64 KiB chunks and
 * reports the bytes libuv confirmed, short of the request
 * only when its deadline passes. A chunk still in flight
 * at the deadline is not recalled: libuv owns the queued
 * bytes and delivers them as the child reads, so the
 * caller must not rewrite the unconfirmed remainder (the
 * synchronous Windows write has the same confirmed-chunk
 * shape). The next write queues behind it or fails while
 * it is still in flight, exactly as a second synchronous
 * pipe operation fails.
 *
 * Callbacks never run Freya code and never complete an
 * operation: they record state (exit, end of file, bytes,
 * write progress) and enqueue the pending operation's
 * future for the scheduler to poll, so completion,
 * cancellation, and error capture keep running where they
 * run for every other primitive. Each operation retains
 * its future and counts as pending io until the poll
 * takes its outcome, it is cancelled, or VM destroy
 * detaches it, releasing the future exactly once on the
 * loop thread in every ending. Cancellation of a wait,
 * read, or write leaves the child running and usable;
 * cancellation of the output form kills and discards the
 * child, because nobody else can collect it. A wait
 * deadline kills the child and reports timed_out, as the
 * synchronous wait does, and discards the capture pipes so
 * a grandchild holding them open cannot stretch the wait
 * past the deadline the caller named; kill reports the
 * synchronous
 * status on every platform (POSIX signal 9, Windows exit
 * code 125 with no signal, mapped from libuv's Windows
 * termination report).
 *
 * VM destroy with a child still running kills it, detaches
 * its operations while the heap is whole, and closes its
 * pipes and operation timers, but leaves the process
 * handle open: only the exit callback reaps the child, so
 * closing the handle early would strand a zombie. The
 * destroy drain, or its reaper thread when the exit has
 * not landed yet, runs the loop until the exit callback
 * closes the handle and the glue frees, so destroy never
 * hangs on a running child and never leaves one behind.
 */

#define FREYA_PROC_TABLE_SIZE 64
#define FREYA_PROC_WRITE_CHUNK 65536
/* The longest single operation timer arm, as in
   vm_reactor.c: a further deadline re-arms on fire. */
#define FREYA_PROC_TIMER_CAP_MS INT64_C(31536000000)

enum FreyaProcOpKind {
    PROC_OP_WAIT,
    PROC_OP_READ,
    PROC_OP_WRITE
};

typedef struct FreyaProcPipe {
    FreyaProcChild *child;
    int which; /* 0 stdin, 1 stdout, 2 stderr */
} FreyaProcPipe;

struct FreyaProcChild {
    FreyaReactor *reactor;
    FreyaVm *vm; /* loop thread only; NULL once detached */
    int slot; /* table slot, or -1 once consumed/detached */
    int64_t generation;
    int64_t pid;
    int capture;
    int interactive;
    int stdin_piped;
    int stdin_closed;
    int exited;
    int64_t status;
    int64_t signal;
    int killed; /* kill issued through this glue */
    int timed_out;
    int overflow;
    int waiting; /* a wait (sync or async) claimed the child */
    int consumed; /* wait outcome taken, or discarded */
    int detached; /* destroy or output-cancel discard */
    uv_process_t process;
    int process_init;
    int process_closed;
    uv_pipe_t stdin_pipe;
    uv_pipe_t stdout_pipe;
    uv_pipe_t stderr_pipe;
    FreyaProcPipe stdin_tag;
    FreyaProcPipe stdout_tag;
    FreyaProcPipe stderr_tag;
    int stdin_init;
    int stdout_init;
    int stderr_init;
    int stdin_handle_closed;
    int stdout_handle_closed;
    int stderr_handle_closed;
    int out_eof;
    int err_eof;
    Capture out;
    Capture err;
    /* stdin_data feed: one queued write, then close. */
    char *feed_data;
    size_t feed_length;
    size_t feed_sent;
    size_t feed_queued_end;
    uv_write_t feed_request;
    uv_buf_t feed_buffer;
    int feed_pending;
    /* Interactive stdin write chain. The data is owned by
       the child, not the operation, so a chunk in flight
       at the operation deadline or cancellation keeps
       delivering under libuv ownership. */
    char *write_data;
    size_t write_length;
    size_t write_confirmed;
    size_t write_queued_end;
    uv_write_t write_request;
    uv_buf_t write_buffer;
    int write_pending;
    int write_error; /* uv status of the failed chunk */
    FreyaProcOp *wait_op;
    FreyaProcOp *read_op[2];
    FreyaProcOp *write_op;
    FreyaProcChild *next_in_reactor;
};

struct FreyaProcOp {
    enum FreyaProcOpKind kind;
    FreyaProcChild *child;
    FreyaVm *vm;
    FreyaValue future; /* owned; released exactly once */
    int64_t deadline_ms; /* 0: no deadline */
    int stream; /* read: 0 stdout, 1 stderr */
    int64_t max_bytes; /* read */
    int accounted; /* pending-io already settled */
    int finished; /* finish/cancel/detach already issued */
    uv_timer_t timer;
    void *argument;
    FreyaProcDetachFn detach;
};

/* The child table: slot plus generation, under one lock,
   because id and the loop-affinity check read it from
   whichever thread the caller runs on. The glue itself is
   touched only on its loop thread. */
static uv_once_t table_once = UV_ONCE_INIT;
static uv_mutex_t table_lock;
static FreyaProcChild *table_children[FREYA_PROC_TABLE_SIZE];
static int64_t table_generations[FREYA_PROC_TABLE_SIZE];

static void table_init(void) {
    uv_mutex_init(&table_lock);
}

static void table_lock_acquire(void) {
    uv_once(&table_once, table_init);
    uv_mutex_lock(&table_lock);
}

static void table_lock_release(void) {
    uv_mutex_unlock(&table_lock);
}

int freya_vm_reactor_process_is_async_handle(int64_t handle) {
    return handle < 0;
}

static int64_t child_handle(FreyaProcChild *child) {
    return -(child->generation * FREYA_PROC_TABLE_SIZE +
             child->slot + 1);
}

/* Resolves a handle to its child, or NULL for a stale one,
   reading the affinity fields under the table lock: the
   caller may run on another thread while the loop thread
   frees the glue after unlinking it, so nothing outside
   the lock may dereference the child until the loop check
   below proves the caller is the loop thread. */
static FreyaProcChild *child_lookup(int64_t handle,
                                    FreyaReactor **reactor_out,
                                    int64_t *pid_out) {
    FreyaProcChild *child;
    int64_t encoded;
    *reactor_out = NULL;
    *pid_out = 0;
    if (handle >= 0) {
        return NULL;
    }
    encoded = -handle - 1;
    table_lock_acquire();
    child = table_children[encoded % FREYA_PROC_TABLE_SIZE];
    if (child == NULL ||
        child->generation != encoded / FREYA_PROC_TABLE_SIZE) {
        child = NULL;
    } else {
        *reactor_out = child->reactor;
        *pid_out = child->pid;
    }
    table_lock_release();
    return child;
}

/* Removes the child from the table so its handle is stale
   from here on. Loop thread only. */
static void child_unlink_table(FreyaProcChild *child) {
    if (child->slot < 0) {
        return;
    }
    table_lock_acquire();
    if (table_children[child->slot] == child) {
        table_children[child->slot] = NULL;
        table_generations[child->slot]++;
    }
    table_lock_release();
    child->slot = -1;
}

static void child_maybe_free(FreyaProcChild *child);

/* Enqueues an operation future for the scheduler. The
   operation may already be finished (a callback racing
   cancellation on the same loop thread cannot interleave,
   so this is only the finished check). */
static void op_enqueue(FreyaProcOp *op) {
    if (op != NULL && !op->finished) {
        freya_vm_future_enqueue(op->vm, op->future);
    }
}

static void child_kill(FreyaProcChild *child) {
    if (!child->exited && child->process_init &&
        !child->process_closed) {
        child->killed = 1;
        /* SIGKILL is 9 on POSIX; on Windows libuv maps any
           signal to TerminateProcess and reports it back as
           the term signal, which the exit callback maps to
           the synchronous 125 status. */
        (void)uv_process_kill(&child->process, 9);
    }
}

/* Every pipe close goes through the tagged callback, the
   only place handle closure is recorded. */
static void proc_pipe_close_issue(FreyaProcChild *child,
                                  int which);

/* Deadline expiry: kill, and discard the capture pipes so
   the wait completes when the child exits even if a
   grandchild inherited the pipe write ends. Output already
   drained stays in the captures; what is still in the
   kernel pipe buffer past the deadline is lost, which is
   what a deadline means. */
static void child_deadline_kill(FreyaProcChild *child) {
    child->timed_out = 1;
    child_kill(child);
    child->out_eof = 1;
    child->err_eof = 1;
    proc_pipe_close_issue(child, 1);
    proc_pipe_close_issue(child, 2);
}

static void proc_pipe_close(uv_handle_t *handle) {
    FreyaProcPipe *tag = (FreyaProcPipe *)handle->data;
    FreyaProcChild *child = tag->child;
    if (tag->which == 0) {
        child->stdin_handle_closed = 1;
    } else if (tag->which == 1) {
        child->stdout_handle_closed = 1;
        child->out_eof = 1;
    } else {
        child->stderr_handle_closed = 1;
        child->err_eof = 1;
    }
    child_maybe_free(child);
}

static void proc_pipe_close_issue(FreyaProcChild *child,
                                  int which) {
    uv_pipe_t *pipe = which == 0   ? &child->stdin_pipe
                      : which == 1 ? &child->stdout_pipe
                                   : &child->stderr_pipe;
    int initialized = which == 0   ? child->stdin_init
                      : which == 1 ? child->stdout_init
                                   : child->stderr_init;
    if (initialized && !uv_is_closing((uv_handle_t *)pipe)) {
        uv_close((uv_handle_t *)pipe, proc_pipe_close);
    }
}

static void proc_process_close(uv_handle_t *handle) {
    FreyaProcChild *child =
        (FreyaProcChild *)handle->data;
    child->process_closed = 1;
    child_maybe_free(child);
}

/* Frees the glue exactly once, when the child is consumed
   or discarded, has exited (or never spawned), and every
   handle and queued write has landed. Called from every
   callback and teardown path; the conditions are the
   whole lifetime rule, so no path frees early or twice. */
static void child_maybe_free(FreyaProcChild *child) {
    FreyaReactor *reactor = child->reactor;
    FreyaProcChild **link;
    if (!child->consumed && !child->detached) {
        return;
    }
    if (!child->exited || child->feed_pending ||
        child->write_pending || child->wait_op != NULL ||
        child->read_op[0] != NULL || child->read_op[1] != NULL ||
        child->write_op != NULL) {
        return;
    }
    if ((child->process_init && !child->process_closed) ||
        (child->stdin_init && !child->stdin_handle_closed) ||
        (child->stdout_init && !child->stdout_handle_closed) ||
        (child->stderr_init && !child->stderr_handle_closed)) {
        return;
    }
    for (link = &reactor->proc_children; *link != NULL;
         link = &(*link)->next_in_reactor) {
        if (*link == child) {
            *link = child->next_in_reactor;
            break;
        }
    }
    free(child->feed_data);
    free(child->write_data);
    free(child->out.data);
    free(child->err.data);
    free(child);
}

/* Closes stdin once: the feed finishing, close_stdin, a
   wait claiming an interactive child, or discard. A queued
   feed or write chunk keeps its buffer until its callback
   reports the cancellation. */
static void child_close_stdin(FreyaProcChild *child) {
    if (child->stdin_closed) {
        return;
    }
    child->stdin_closed = 1;
    proc_pipe_close_issue(child, 0);
}

static int child_wait_ready(FreyaProcChild *child) {
    if (!child->exited) {
        return 0;
    }
    if (!child->capture || child->overflow) {
        return 1;
    }
    return child->out_eof && child->err_eof;
}

static void child_maybe_enqueue_wait(FreyaProcChild *child) {
    if (child_wait_ready(child)) {
        op_enqueue(child->wait_op);
    }
}

static void proc_exit(uv_process_t *process, int64_t exit_status,
                      int term_signal) {
    FreyaProcChild *child = (FreyaProcChild *)process->data;
    child->exited = 1;
    if (child->timed_out) {
        child->status = -1;
        child->signal = 0;
#if !defined(_WIN32)
        if (term_signal != 0) {
            child->signal = term_signal;
        }
#endif
    } else if (term_signal != 0) {
#if defined(_WIN32)
        /* libuv terminated the child with exit code 1 and
           reports the signal it was asked for; the
           synchronous Windows kill reports 125 and no
           signal. A natural exit code other than 1 racing
           the kill keeps its own status. */
        if (child->killed && exit_status == 1) {
            child->status = 125;
        } else {
            child->status = exit_status;
        }
        child->signal = 0;
#else
        child->status = -1;
        child->signal = term_signal;
#endif
    } else {
        child->status = exit_status;
        child->signal = 0;
    }
    if (!uv_is_closing((uv_handle_t *)process)) {
        uv_close((uv_handle_t *)process, proc_process_close);
    }
    child_maybe_enqueue_wait(child);
    child_maybe_free(child);
}

static void proc_alloc(uv_handle_t *handle, size_t suggested,
                       uv_buf_t *buffer) {
    (void)handle;
    (void)suggested;
    buffer->base = (char *)malloc(FREYA_PROC_WRITE_CHUNK);
    buffer->len = buffer->base == NULL
                      ? 0
                      : FREYA_PROC_WRITE_CHUNK;
}

static void proc_read(uv_stream_t *stream, ssize_t nread,
                      const uv_buf_t *buffer) {
    FreyaProcPipe *tag = (FreyaProcPipe *)stream->data;
    FreyaProcChild *child = tag->child;
    int stream_index = tag->which - 1; /* 0 stdout, 1 stderr */
    Capture *capture = stream_index == 0 ? &child->out
                                         : &child->err;
    if (nread > 0) {
        if (!freya_cmd_capture_append(capture, buffer->base,
                                      (size_t)nread)) {
            /* Past the capture bound: kill and discard, as
               the synchronous wait does, and let the wait
               or read report the limit instead of growing
               without bound or hanging on a grandchild
               holding the pipe. */
            child->overflow = 1;
            child_kill(child);
            proc_pipe_close_issue(child, 1);
            proc_pipe_close_issue(child, 2);
            op_enqueue(child->read_op[0]);
            op_enqueue(child->read_op[1]);
            child_maybe_enqueue_wait(child);
        } else {
            op_enqueue(child->read_op[stream_index]);
        }
    } else if (nread < 0) {
        /* End of file, or a read error that ends the stream
           the same way for the caller. */
        if (stream_index == 0) {
            child->out_eof = 1;
        } else {
            child->err_eof = 1;
        }
        proc_pipe_close_issue(child, tag->which);
        op_enqueue(child->read_op[stream_index]);
        child_maybe_enqueue_wait(child);
    }
    free(buffer->base);
}

static void feed_issue_next(FreyaProcChild *child);

static void proc_feed_done(uv_write_t *request, int status) {
    FreyaProcChild *child = (FreyaProcChild *)request->data;
    child->feed_pending = 0;
    if (status == 0) {
        child->feed_sent = child->feed_queued_end;
        if (child->feed_sent < child->feed_length &&
            !child->stdin_closed) {
            feed_issue_next(child);
            return;
        }
    }
    /* A broken pipe is the child leaving early: the feed
       ends and stdin closes either way. */
    free(child->feed_data);
    child->feed_data = NULL;
    child->feed_length = 0;
    child->feed_sent = 0;
    child_close_stdin(child);
    child_maybe_free(child);
}

static void feed_issue_next(FreyaProcChild *child) {
    size_t remaining = child->feed_length - child->feed_sent;
    size_t chunk = remaining > FREYA_PROC_WRITE_CHUNK
                       ? FREYA_PROC_WRITE_CHUNK
                       : remaining;
    child->feed_queued_end = child->feed_sent + chunk;
    child->feed_buffer = uv_buf_init(
        child->feed_data + child->feed_sent,
        (unsigned int)chunk);
    child->feed_request.data = child;
    child->feed_pending = 1;
    if (uv_write(&child->feed_request,
                 (uv_stream_t *)&child->stdin_pipe,
                 &child->feed_buffer, 1, proc_feed_done) != 0) {
        child->feed_pending = 0;
        free(child->feed_data);
        child->feed_data = NULL;
        child->feed_length = 0;
        child->feed_sent = 0;
        child_close_stdin(child);
    }
}

static void write_issue_next(FreyaProcChild *child);

static void proc_write_done(uv_write_t *request, int status) {
    FreyaProcChild *child = (FreyaProcChild *)request->data;
    child->write_pending = 0;
    if (status == 0) {
        child->write_confirmed = child->write_queued_end;
        if (child->write_confirmed < child->write_length &&
            !child->stdin_closed) {
            write_issue_next(child);
        }
    } else {
        child->write_error = status;
    }
    if (!child->write_pending) {
        /* The chain landed or failed: the operation outcome
           is ready, and an abandoned chain frees its buffer
           here so the next write starts clean. */
        op_enqueue(child->write_op);
        if (child->write_op == NULL) {
            free(child->write_data);
            child->write_data = NULL;
            child->write_length = 0;
            child->write_confirmed = 0;
            child->write_queued_end = 0;
            child->write_error = 0;
        }
    }
    child_maybe_free(child);
}

static void write_issue_next(FreyaProcChild *child) {
    size_t remaining = child->write_length -
                       child->write_confirmed;
    size_t chunk = remaining > FREYA_PROC_WRITE_CHUNK
                       ? FREYA_PROC_WRITE_CHUNK
                       : remaining;
    int status;
    child->write_queued_end = child->write_confirmed + chunk;
    child->write_buffer = uv_buf_init(
        child->write_data + child->write_confirmed,
        (unsigned int)chunk);
    child->write_request.data = child;
    status = uv_write(&child->write_request,
                      (uv_stream_t *)&child->stdin_pipe,
                      &child->write_buffer, 1, proc_write_done);
    if (status != 0) {
        child->write_pending = 0;
        child->write_error = status;
        op_enqueue(child->write_op);
        return;
    }
    child->write_pending = 1;
}

/* Spawn failure text: the synchronous shape, program
   first. On POSIX the uv error is the negated errno the
   child reported, so strerror matches the synchronous
   text exactly; on Windows libuv has already mapped the
   system error, and its text stands. */
static char *spawn_error_text(const char *program, int status) {
#if defined(_WIN32)
    return freya_cmd_error_format(program, uv_strerror(status));
#else
    return freya_cmd_error_format(program,
                                  strerror(-status));
#endif
}

int freya_vm_reactor_process_spawn(FreyaVm *vm,
                                   const FreyaCommandSpec *given,
                                   int64_t *handle_out,
                                   char **error_out) {
    FreyaCommandSpec normalized = *given;
    const FreyaCommandSpec *spec = &normalized;
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    EnvList env;
    char *program = NULL;
    char **argv = NULL;
    char **envp = NULL;
    FreyaProcChild *child = NULL;
    uv_process_options_t options;
    uv_stdio_container_t stdio[3];
    size_t i;
    int slot;
    int status;
    if (normalized.interactive) {
        normalized.stdin_piped = 1;
        normalized.capture = 1;
        normalized.stdin_data = NULL;
        normalized.stdin_length = 0;
    }
    *error_out = NULL;
    if (reactor == NULL) {
        *error_out = freya_cmd_duplicate_text(
            "could not create the asynchronous reactor");
        return 0;
    }
    if (spec->argc == 0 || spec->argv[0][0] == '\0') {
        *error_out = freya_cmd_duplicate_text(
            "process::command program is empty");
        return 0;
    }
    if (!freya_cmd_env_build(spec, &env)) {
        *error_out = freya_cmd_duplicate_text(
            "process::command environment entry must be "
            "NAME=value");
        return 0;
    }
    program = freya_cmd_resolve_program(spec->argv[0], &env);
    if (program == NULL) {
        *error_out = freya_cmd_error_format(
            spec->argv[0], "program not found in PATH");
        freya_cmd_env_list_free(&env);
        return 0;
    }
    argv = (char **)calloc(spec->argc + 1, sizeof *argv);
    envp = (char **)calloc(env.count + 1, sizeof *envp);
    child = (FreyaProcChild *)freya_xrealloc(NULL, sizeof *child);
    memset(child, 0, sizeof *child);
    if (argv == NULL || envp == NULL) {
        *error_out = freya_cmd_duplicate_text("out of memory");
        goto fail_early;
    }
    argv[0] = program;
    for (i = 1; i < spec->argc; i++) {
        argv[i] = (char *)spec->argv[i];
    }
    for (i = 0; i < env.count; i++) {
        envp[i] = env.items[i];
    }
    /* Claim a table slot before spawning, so a full table
       fails without starting a child nobody can name. */
    table_lock_acquire();
    for (slot = 0; slot < FREYA_PROC_TABLE_SIZE; slot++) {
        if (table_children[slot] == NULL) {
            break;
        }
    }
    if (slot == FREYA_PROC_TABLE_SIZE) {
        table_lock_release();
        *error_out = freya_cmd_duplicate_text(
            "process::command too many live children");
        goto fail_early;
    }
    child->slot = slot;
    child->generation = table_generations[slot];
    table_children[slot] = child;
    table_lock_release();

    child->reactor = reactor;
    child->vm = vm;
    child->capture = spec->capture;
    child->interactive = spec->interactive;
    child->stdin_piped = spec->stdin_piped;
    child->stdin_tag.child = child;
    child->stdin_tag.which = 0;
    child->stdout_tag.child = child;
    child->stdout_tag.which = 1;
    child->stderr_tag.child = child;
    child->stderr_tag.which = 2;
    child->next_in_reactor = reactor->proc_children;
    reactor->proc_children = child;
    if (spec->stdin_piped && !spec->interactive &&
        spec->stdin_length > 0) {
        child->feed_data = freya_cmd_duplicate_range(
            spec->stdin_data, spec->stdin_length);
        if (child->feed_data == NULL) {
            *error_out =
                freya_cmd_duplicate_text("out of memory");
            goto fail_spawned;
        }
        child->feed_length = spec->stdin_length;
    }
    memset(stdio, 0, sizeof stdio);
    if (spec->stdin_piped) {
        if (uv_pipe_init(&reactor->loop, &child->stdin_pipe,
                         0) != 0) {
            *error_out = freya_cmd_duplicate_text(
                "process::command pipe failed");
            goto fail_spawned;
        }
        child->stdin_init = 1;
        child->stdin_pipe.data = &child->stdin_tag;
        stdio[0].flags = UV_CREATE_PIPE | UV_READABLE_PIPE;
        stdio[0].data.stream = (uv_stream_t *)&child->stdin_pipe;
    } else {
        /* The null device, as the synchronous spawn gives. */
        stdio[0].flags = UV_IGNORE;
        child->stdin_closed = 1;
    }
    if (spec->capture) {
        if (uv_pipe_init(&reactor->loop, &child->stdout_pipe,
                         0) != 0) {
            *error_out = freya_cmd_duplicate_text(
                "process::command pipe failed");
            goto fail_spawned;
        }
        child->stdout_init = 1;
        if (uv_pipe_init(&reactor->loop, &child->stderr_pipe,
                         0) != 0) {
            *error_out = freya_cmd_duplicate_text(
                "process::command pipe failed");
            goto fail_spawned;
        }
        child->stderr_init = 1;
        child->stdout_pipe.data = &child->stdout_tag;
        child->stderr_pipe.data = &child->stderr_tag;
        stdio[1].flags = UV_CREATE_PIPE | UV_WRITABLE_PIPE;
        stdio[1].data.stream =
            (uv_stream_t *)&child->stdout_pipe;
        stdio[2].flags = UV_CREATE_PIPE | UV_WRITABLE_PIPE;
        stdio[2].data.stream =
            (uv_stream_t *)&child->stderr_pipe;
    } else {
        stdio[1].flags = UV_INHERIT_FD;
        stdio[1].data.fd = 1;
        stdio[2].flags = UV_INHERIT_FD;
        stdio[2].data.fd = 2;
        child->out_eof = 1;
        child->err_eof = 1;
    }
    memset(&options, 0, sizeof options);
    options.exit_cb = proc_exit;
    options.file = program;
    options.args = argv;
    /* An empty list is an empty environment, not the
       inherited one: env_clear with no entries. */
    options.env = envp;
    options.cwd = spec->cwd != NULL && spec->cwd[0] != '\0'
                      ? spec->cwd
                      : NULL;
    options.stdio = stdio;
    options.stdio_count = 3;
    /* The resolved program is used as given, exactly as
       the synchronous CreateProcess call uses it: no
       second PATH search and no batch-file rewriting. */
    options.flags = UV_PROCESS_WINDOWS_FILE_PATH_EXACT_NAME;
    child->process.data = child;
    status = uv_spawn(&reactor->loop, &child->process,
                      &options);
    child->process_init = 1;
    if (status != 0) {
        *error_out = spawn_error_text(spec->argv[0], status);
        goto fail_spawned;
    }
    child->pid = (int64_t)uv_process_get_pid(&child->process);
    if (spec->capture &&
        (uv_read_start((uv_stream_t *)&child->stdout_pipe,
                       proc_alloc, proc_read) != 0 ||
         uv_read_start((uv_stream_t *)&child->stderr_pipe,
                       proc_alloc, proc_read) != 0)) {
        *error_out = freya_cmd_duplicate_text(
            "process::command cannot start pipe readers");
        child_kill(child);
        goto fail_spawned;
    }
    if (spec->stdin_piped && !spec->interactive) {
        if (child->feed_length == 0) {
            child_close_stdin(child);
        } else {
            feed_issue_next(child);
        }
    }
    *handle_out = child_handle(child);
    free(argv);
    free(envp);
    free(program);
    freya_cmd_env_list_free(&env);
    return 1;
fail_spawned:
    /* No child runs under this handle: unlink it, close
       every initialized handle, and let the close
       callbacks free the glue. A child that did spawn
       before a reader failure was killed above and is
       reaped by its exit callback. */
    child_unlink_table(child);
    child->detached = 1;
    if (!child->process_init || child->pid == 0) {
        child->exited = 1;
    }
    child->out_eof = 1;
    child->err_eof = 1;
    if (child->process_init && child->pid == 0 &&
        !uv_is_closing((uv_handle_t *)&child->process)) {
        /* Never spawned: no exit callback is coming. A
           spawned child keeps its handle until the exit
           callback reaps it. */
        uv_close((uv_handle_t *)&child->process,
                 proc_process_close);
    }
    proc_pipe_close_issue(child, 0);
    proc_pipe_close_issue(child, 1);
    proc_pipe_close_issue(child, 2);
    child_maybe_free(child);
fail_early:
    free(argv);
    free(envp);
    free(program);
    freya_cmd_env_list_free(&env);
    if (child != NULL && child->reactor == NULL) {
        free(child);
    }
    return 0;
}

int64_t freya_vm_reactor_process_id(int64_t handle) {
    FreyaReactor *reactor;
    int64_t pid;
    (void)child_lookup(handle, &reactor, &pid);
    return pid;
}

/* The loop-affinity gate every operation passes: the child
   must exist and belong to this VM's reactor. */
static FreyaProcChild *child_for_vm(FreyaVm *vm, int64_t handle,
                                    char **error_out) {
    FreyaReactor *reactor;
    int64_t pid;
    FreyaProcChild *child = child_lookup(handle, &reactor, &pid);
    if (child == NULL) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child already waited on");
        return NULL;
    }
    if (vm->reactor == NULL || reactor != vm->reactor) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child belongs to another event "
            "loop; use the loop that spawned it");
        return NULL;
    }
    return child;
}

int freya_vm_reactor_process_kill(FreyaVm *vm, int64_t handle,
                                  char **error_out) {
    FreyaProcChild *child = child_for_vm(vm, handle, error_out);
    if (child == NULL) {
        return 0;
    }
    child_kill(child);
    return 1;
}

int freya_vm_reactor_process_close_stdin(FreyaVm *vm,
                                         int64_t handle,
                                         char **error_out) {
    FreyaProcChild *child = child_for_vm(vm, handle, error_out);
    if (child == NULL) {
        return 0;
    }
    if (!child->interactive) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child has no interactive "
            "pipes; use spawn_piped_asynchronous");
        return 0;
    }
    if (child->waiting) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child already waited on");
        return 0;
    }
    if (child->write_op != NULL) {
        *error_out = freya_cmd_duplicate_text(
            "process::command pipe operation in progress");
        return 0;
    }
    /* An abandoned write chunk still in flight does not
       block closing: closing stdin cancels its delivery. */
    child_close_stdin(child);
    return 1;
}

/* ---- Operations ---- */

static void op_timer_close(uv_handle_t *handle) {
    FreyaProcOp *op = (FreyaProcOp *)handle->data;
    free(op);
}

static uint64_t op_timer_timeout(int64_t deadline_ms) {
    int64_t remaining = deadline_ms - freya_now_ms();
    if (remaining < 0) {
        remaining = 0;
    }
    if (remaining > FREYA_PROC_TIMER_CAP_MS) {
        remaining = FREYA_PROC_TIMER_CAP_MS;
    }
    return (uint64_t)remaining;
}

static void op_timer_fire(uv_timer_t *timer) {
    FreyaProcOp *op = (FreyaProcOp *)timer->data;
    if (op->finished) {
        return;
    }
    if (freya_now_ms() < op->deadline_ms) {
        uv_timer_start(timer, op_timer_fire,
                       op_timer_timeout(op->deadline_ms), 0);
        return;
    }
    /* Enqueue only: the poll that follows observes the
       expired deadline and acts on it (kill for a wait,
       timed_out for a read, the confirmed count for a
       write), so no completion logic runs in a callback. */
    op_enqueue(op);
}

/* Settles pending-io accounting exactly once. */
static void op_account(FreyaProcOp *op) {
    if (!op->accounted) {
        op->accounted = 1;
        if (op->child->reactor->pending_io > 0) {
            op->child->reactor->pending_io--;
        }
    }
}

static int64_t deadline_from(int64_t timeout_ms) {
    int64_t now = freya_now_ms();
    if (timeout_ms <= 0) {
        return 0;
    }
    if (timeout_ms > INT64_MAX - now) {
        return INT64_MAX;
    }
    return now + timeout_ms;
}

static FreyaProcOp *op_create(FreyaVm *vm, FreyaValue future,
                              FreyaProcChild *child,
                              enum FreyaProcOpKind kind,
                              int64_t timeout_ms,
                              void *argument,
                              FreyaProcDetachFn detach,
                              char **error_out) {
    FreyaProcOp *op =
        (FreyaProcOp *)freya_xrealloc(NULL, sizeof *op);
    memset(op, 0, sizeof *op);
    op->kind = kind;
    op->child = child;
    op->vm = vm;
    op->future = freya_value_retain(future);
    op->deadline_ms = deadline_from(timeout_ms);
    op->argument = argument;
    op->detach = detach;
    if (uv_timer_init(&child->reactor->loop, &op->timer) != 0) {
        freya_value_release(op->future);
        free(op);
        *error_out = freya_cmd_duplicate_text(
            "could not start a timer");
        return NULL;
    }
    op->timer.data = op;
    if (op->deadline_ms != 0 &&
        uv_timer_start(&op->timer, op_timer_fire,
                       op_timer_timeout(op->deadline_ms),
                       0) != 0) {
        uv_close((uv_handle_t *)&op->timer, op_timer_close);
        freya_value_release(op->future);
        *error_out = freya_cmd_duplicate_text(
            "could not start a timer");
        return NULL;
    }
    child->reactor->pending_io++;
    return op;
}

/* Tears an operation down exactly once: unlink from the
   child, settle accounting, stop and close the timer (its
   close callback frees the operation), and release the
   future reference here, on the loop thread. The caller
   has already taken any outcome. */
static void op_teardown(FreyaProcOp *op) {
    FreyaProcChild *child = op->child;
    FreyaValue future;
    if (op->finished) {
        return;
    }
    op->finished = 1;
    if (child->wait_op == op) {
        child->wait_op = NULL;
    }
    if (child->read_op[0] == op) {
        child->read_op[0] = NULL;
    }
    if (child->read_op[1] == op) {
        child->read_op[1] = NULL;
    }
    if (child->write_op == op) {
        child->write_op = NULL;
        if (!child->write_pending) {
            free(child->write_data);
            child->write_data = NULL;
            child->write_length = 0;
            child->write_confirmed = 0;
            child->write_queued_end = 0;
            child->write_error = 0;
        }
        /* A chunk still in flight keeps its buffer and
           delivers under libuv ownership; its callback
           frees the buffer when the chain lands. */
    }
    op_account(op);
    uv_timer_stop(&op->timer);
    if (!uv_is_closing((uv_handle_t *)&op->timer)) {
        uv_close((uv_handle_t *)&op->timer, op_timer_close);
    }
    future = op->future;
    op->future = freya_value_void();
    freya_value_release(future);
    child_maybe_free(child);
}

void freya_vm_reactor_process_op_finish(FreyaProcOp *op) {
    op_teardown(op);
}

void freya_vm_reactor_process_op_cancel(FreyaProcOp *op,
                                        int kill_child) {
    FreyaProcChild *child = op->child;
    if (kill_child) {
        /* The output form: nobody else can collect this
           child, so cancellation kills and discards it. The
           glue frees when the exit callback reaps it and
           the pipes close. */
        child_unlink_table(child);
        child->detached = 1;
        child->waiting = 0;
        child_kill(child);
        child_close_stdin(child);
        proc_pipe_close_issue(child, 1);
        proc_pipe_close_issue(child, 2);
    } else if (op->kind == PROC_OP_WAIT) {
        /* The wait is retryable: the child keeps running. */
        child->waiting = 0;
    }
    op_teardown(op);
}

void freya_vm_reactor_process_discard(FreyaVm *vm,
                                      int64_t handle) {
    char *error = NULL;
    FreyaProcChild *child = child_for_vm(vm, handle, &error);
    free(error);
    if (child == NULL) {
        return;
    }
    child_unlink_table(child);
    child->detached = 1;
    child->waiting = 0;
    child_kill(child);
    child_close_stdin(child);
    proc_pipe_close_issue(child, 1);
    proc_pipe_close_issue(child, 2);
    child_maybe_free(child);
}

/* Claims the child for a wait, sync or async: no pipe
   operation pending, not already waiting, and an
   interactive child's stdin closes so a child reading to
   end of file can finish, as the synchronous wait does. */
static int child_claim_wait(FreyaProcChild *child,
                            char **error_out) {
    if (child->waiting) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child already waited on");
        return 0;
    }
    if (child->read_op[0] != NULL || child->read_op[1] != NULL ||
        child->write_op != NULL) {
        /* An abandoned write chunk still in flight is not
           an operation: the wait closes stdin, cancelling
           its delivery, and collects the child. */
        *error_out = freya_cmd_duplicate_text(
            "process::command pipe operation in progress");
        return 0;
    }
    child->waiting = 1;
    if (child->interactive) {
        child_close_stdin(child);
    }
    return 1;
}

/* Takes the finished wait outcome, consuming the child:
   its handle is stale from here and the glue frees once
   the handles close. Returns the synchronous wait result:
   0 only on capture overflow, with the limit message. */
static int child_take_output(FreyaProcChild *child,
                             FreyaCommandOutput *output) {
    memset(output, 0, sizeof *output);
    output->status = child->status;
    output->signal = child->signal;
    output->timed_out = child->timed_out;
    output->interactive = child->interactive;
    output->stdout_data = child->out.data;
    output->stdout_length = child->out.length;
    output->stderr_data = child->err.data;
    output->stderr_length = child->err.length;
    child->out.data = NULL;
    child->out.length = 0;
    child->out.capacity = 0;
    child->err.data = NULL;
    child->err.length = 0;
    child->err.capacity = 0;
    child_unlink_table(child);
    child->consumed = 1;
    child->waiting = 0;
    child_close_stdin(child);
    proc_pipe_close_issue(child, 1);
    proc_pipe_close_issue(child, 2);
    if (output->stdout_data == NULL) {
        output->stdout_data = freya_cmd_duplicate_text("");
    }
    if (output->stderr_data == NULL) {
        output->stderr_data = freya_cmd_duplicate_text("");
    }
    if (child->overflow) {
        output->error = freya_cmd_duplicate_text(
            "process::command captured output exceeds the "
            "64 MiB limit");
        child_maybe_free(child);
        return 0;
    }
    child_maybe_free(child);
    return 1;
}

FreyaProcOp *freya_vm_reactor_process_wait_start(
    FreyaVm *vm, FreyaValue future, int64_t handle,
    int64_t timeout_ms, void *argument,
    FreyaProcDetachFn detach, char **error_out) {
    FreyaProcChild *child = child_for_vm(vm, handle, error_out);
    FreyaProcOp *op;
    if (child == NULL) {
        return NULL;
    }
    if (!child_claim_wait(child, error_out)) {
        return NULL;
    }
    op = op_create(vm, future, child, PROC_OP_WAIT, timeout_ms,
                   argument, detach, error_out);
    if (op == NULL) {
        child->waiting = 0;
        return NULL;
    }
    child->wait_op = op;
    if (child_wait_ready(child)) {
        op_enqueue(op);
    }
    return op;
}

FreyaProcOp *freya_vm_reactor_process_read_start(
    FreyaVm *vm, FreyaValue future, int64_t handle, int stream,
    int64_t max_bytes, int64_t timeout_ms, void *argument,
    FreyaProcDetachFn detach, char **error_out) {
    FreyaProcChild *child = child_for_vm(vm, handle, error_out);
    FreyaProcOp *op;
    if (child == NULL) {
        return NULL;
    }
    if (!child->interactive) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child has no interactive "
            "pipes; use spawn_piped_asynchronous");
        return NULL;
    }
    if (child->waiting) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child already waited on");
        return NULL;
    }
    if (child->read_op[stream] != NULL) {
        *error_out = freya_cmd_duplicate_text(
            "process::command pipe operation in progress");
        return NULL;
    }
    op = op_create(vm, future, child, PROC_OP_READ, timeout_ms,
                   argument, detach, error_out);
    if (op == NULL) {
        return NULL;
    }
    op->stream = stream;
    op->max_bytes = max_bytes;
    child->read_op[stream] = op;
    return op;
}

FreyaProcOp *freya_vm_reactor_process_write_start(
    FreyaVm *vm, FreyaValue future, int64_t handle,
    const char *data, size_t length, int64_t timeout_ms,
    void *argument, FreyaProcDetachFn detach,
    char **error_out) {
    FreyaProcChild *child = child_for_vm(vm, handle, error_out);
    FreyaProcOp *op;
    if (child == NULL) {
        return NULL;
    }
    if (!child->interactive) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child has no interactive "
            "pipes; use spawn_piped_asynchronous");
        return NULL;
    }
    if (child->waiting) {
        *error_out = freya_cmd_duplicate_text(
            "process::command child already waited on");
        return NULL;
    }
    if (child->write_op != NULL || child->write_pending) {
        *error_out = freya_cmd_duplicate_text(
            "process::command pipe operation in progress");
        return NULL;
    }
    if (child->stdin_closed) {
        *error_out = freya_cmd_duplicate_text(
            "process::command stdin is closed");
        return NULL;
    }
    op = op_create(vm, future, child, PROC_OP_WRITE, timeout_ms,
                   argument, detach, error_out);
    if (op == NULL) {
        return NULL;
    }
    child->write_data =
        freya_cmd_duplicate_range(data, length);
    if (child->write_data == NULL && length > 0) {
        op_teardown(op);
        *error_out = freya_cmd_duplicate_text("out of memory");
        return NULL;
    }
    child->write_length = length;
    child->write_confirmed = 0;
    child->write_queued_end = 0;
    child->write_error = 0;
    child->write_op = op;
    if (length > 0) {
        write_issue_next(child);
    }
    return op;
}

int freya_vm_reactor_process_op_poll(FreyaProcOp *op,
                                     FreyaCommandOutput *output,
                                     FreyaPipeRead *pipe_read,
                                     int64_t *written_out,
                                     char **error_out) {
    FreyaProcChild *child = op->child;
    int deadline_passed =
        op->deadline_ms != 0 &&
        freya_now_ms() >= op->deadline_ms;
    *error_out = NULL;
    if (op->kind == PROC_OP_WAIT) {
        if (!child_wait_ready(child)) {
            if (deadline_passed && !child->timed_out) {
                child_deadline_kill(child);
            }
            return -1;
        }
        if (!child_take_output(child, output)) {
            *error_out = output->error;
            output->error = NULL;
            return 0;
        }
        return 1;
    }
    if (op->kind == PROC_OP_READ) {
        Capture *capture =
            op->stream == 0 ? &child->out : &child->err;
        int eof = op->stream == 0 ? child->out_eof
                                  : child->err_eof;
        memset(pipe_read, 0, sizeof *pipe_read);
        if (child->overflow) {
            *error_out = freya_cmd_duplicate_text(
                "process::command captured output exceeds "
                "the 64 MiB limit");
            return 0;
        }
        if (capture->length > 0) {
            pipe_read->data = freya_cmd_capture_take(
                capture, (size_t)op->max_bytes,
                &pipe_read->length);
            if (pipe_read->data == NULL) {
                *error_out =
                    freya_cmd_duplicate_text("out of memory");
                return 0;
            }
            return 1;
        }
        if (eof) {
            pipe_read->eof = 1;
            pipe_read->data = freya_cmd_duplicate_text("");
            return 1;
        }
        if (deadline_passed) {
            pipe_read->timed_out = 1;
            pipe_read->data = freya_cmd_duplicate_text("");
            return 1;
        }
        return -1;
    }
    /* Write: done when the chain landed or failed, or the
       deadline passes with the confirmed count standing.
       A failed chain with nothing confirmed is the error;
       a partial write reports its bytes, as the
       synchronous write does. */
    if (child->write_pending && !deadline_passed) {
        return -1;
    }
    if (!child->write_pending && child->write_error != 0 &&
        child->write_confirmed == 0 &&
        child->write_length > 0) {
        *error_out = freya_cmd_error_format(
            "process::command write stdin",
            uv_strerror(child->write_error));
        return 0;
    }
    *written_out = (int64_t)child->write_confirmed;
    return 1;
}

static void sync_wait_timer_fire(uv_timer_t *timer) {
    /* Pure wakeup: the wait loop rechecks its deadline. */
    (void)timer;
}

int freya_vm_reactor_process_wait_sync(
    FreyaVm *vm, int64_t handle, int64_t timeout_ms,
    FreyaCommandOutput *output) {
    FreyaProcChild *child;
    char *error = NULL;
    int64_t deadline = deadline_from(timeout_ms);
    memset(output, 0, sizeof *output);
    child = child_for_vm(vm, handle, &error);
    if (child == NULL) {
        output->error = error;
        return 0;
    }
    if (!child_claim_wait(child, &error)) {
        output->error = error;
        return 0;
    }
    /* Pump this VM's loop, never the scheduler: callbacks
       record child state and enqueue other futures, which
       the next block_on_task turn polls. The deadline is
       checked between turns; a one-shot timer bounds the
       park when the child is the only thing left to wait
       for, so the kill lands at the deadline instead of
       after the child exits on its own. */
    {
        uv_timer_t timer;
        int timer_init = 0;
        if (deadline != 0 &&
            uv_timer_init(&child->reactor->loop, &timer) == 0) {
            timer.data = NULL;
            if (uv_timer_start(&timer, sync_wait_timer_fire,
                               op_timer_timeout(deadline),
                               0) == 0) {
                timer_init = 1;
            } else {
                uv_close((uv_handle_t *)&timer, NULL);
            }
        }
        while (!child_wait_ready(child)) {
            if (deadline != 0 && !child->timed_out &&
                freya_now_ms() >= deadline) {
                child_deadline_kill(child);
            }
            uv_run(&child->reactor->loop, UV_RUN_ONCE);
        }
        if (timer_init) {
            uv_timer_stop(&timer);
            uv_close((uv_handle_t *)&timer, NULL);
            /* Run the closing callback before returning, so
               no handle outlives this stack frame. */
            uv_run(&child->reactor->loop, UV_RUN_NOWAIT);
        }
    }
    return child_take_output(child, output);
}

/* ---- VM destroy ---- */

size_t freya_vm_reactor_process_remaining(
    FreyaReactor *reactor) {
    size_t count = 0;
    FreyaProcChild *child;
    for (child = reactor->proc_children; child != NULL;
         child = child->next_in_reactor) {
        count++;
    }
    return count;
}

int freya_vm_reactor_process_is_process_handle(
    uv_handle_t *handle) {
    return uv_handle_get_type(handle) == UV_PROCESS;
}

/* Detaches one operation at destroy: the state teardown
   runs while the heap is whole, then the operation
   releases its future exactly once. */
static void op_detach_destroy(FreyaProcOp *op) {
    if (op == NULL) {
        return;
    }
    if (op->detach != NULL) {
        op->detach(op->argument);
    }
    op_teardown(op);
}

size_t freya_vm_reactor_process_destroy(
    FreyaReactor *reactor) {
    FreyaProcChild *child = reactor->proc_children;
    while (child != NULL) {
        FreyaProcChild *next = child->next_in_reactor;
        child_unlink_table(child);
        child->detached = 1;
        child->vm = NULL;
        op_detach_destroy(child->wait_op);
        op_detach_destroy(child->read_op[0]);
        op_detach_destroy(child->read_op[1]);
        op_detach_destroy(child->write_op);
        child->waiting = 0;
        /* Kill and close the pipes; the process handle
           stays open until the exit callback reaps the
           child, in the destroy drain or on its reaper. */
        child_kill(child);
        child_close_stdin(child);
        proc_pipe_close_issue(child, 1);
        proc_pipe_close_issue(child, 2);
        child_maybe_free(child);
        child = next;
    }
    return freya_vm_reactor_process_remaining(reactor);
}
