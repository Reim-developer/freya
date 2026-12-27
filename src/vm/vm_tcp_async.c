#define _POSIX_C_SOURCE 200809L

#include "vm/net.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "vm/platform.h"

/* Async TCP: connect, read, write, and accept on the libuv
 * reactor, with the synchronous std/tcp Result contract
 * unchanged. The operation is a primitive future; its first
 * poll starts the operation, later polls attempt one
 * nonblocking call and wait on uv_poll readiness
 * (vm_reactor_tcp.c) plus a uv_timer deadline where the
 * synchronous form has one: 30 seconds shared by resolution
 * and connection establishment for connect, 30 seconds of
 * inactivity for read and write, and no deadline for accept,
 * exactly as the blocking forms behave. One attempt is one
 * recv, one send, or one accept, so partial reads and
 * writes surface the same counts the synchronous forms
 * return, and end of stream is an empty Success.
 *
 * Streams and listeners are the same integer handles the
 * synchronous forms use. An operation borrows the socket
 * behind the handle (net.c switches it nonblocking for the
 * first borrow and back at the last release), so a stream
 * moves between connect_async, read, write_async, and
 * close with no migration and no loop affinity: sequential
 * operations may run on different VM loops, and a read and
 * a write on one stream wait at once through the multiplexed
 * poll handle. Concurrent operations on one handle in the
 * same direction race for the bytes, as concurrent
 * synchronous calls do; closing a handle with an operation
 * pending fails that operation with the closed-handle
 * Failure, promptly, and closing twice is a no-op.
 *
 * Hostname resolution for connect_async is c-ares, the same
 * resolver and the same NSS and mDNS boundary as the
 * synchronous connect. A numeric literal resolves locally
 * on the loop thread and never touches the network or the
 * threadpool. A name queues resolution on the libuv
 * threadpool, where c-ares drives its own sockets bounded
 * by the shared deadline and expiry cancels the query; the
 * loop then tries every resolved address in order, one
 * nonblocking connect at a time polled for writability.
 * Cancellation during resolution completes the future
 * cancelled at once; queued resolution never runs, running
 * resolution finishes into the discard, and no socket is
 * created for a cancelled connect. Cancellation in any
 * phase is delivered by the scheduler poll, never inside a
 * libuv callback, and a readiness callback racing
 * cancellation only enqueues the future, so exactly one of
 * completion and cancellation wins.
 *
 * The state is reference counted between the future slot
 * and queued resolution work, tracked by the reactor from
 * the first poll so VM destroy detaches it in every phase,
 * and torn down exactly once: timer cancelled, wait
 * finished before the socket borrow releases, connect
 * socket closed if it never reached the table.
 */

#define FREYA_TCP_TIMEOUT_MS 30000

static int64_t tcp_timeout_override_ms;

void freya_vm_tcp_async_set_timeout_for_test(int64_t timeout_ms) {
    tcp_timeout_override_ms = timeout_ms;
}

static int64_t tcp_timeout_ms(void) {
    return tcp_timeout_override_ms > 0
               ? tcp_timeout_override_ms
               : FREYA_TCP_TIMEOUT_MS;
}

enum {
    SLOT_PRIMITIVE = FREYA_FUT_SLOT_PRIMITIVE,
    SLOT_AUX = FREYA_FUT_SLOT_AUX,
    SLOT_ENUM_INDEX = 9
};

typedef struct TcpState TcpState;
struct TcpState {
    FreyaVm *vm;
    FreyaValue future; /* not owned; the wait and timer glue
                          retain it while pending */
    int primitive;
    size_t enum_index;
    FreyaMutex mutex; /* refcount and resolution result */
    size_t refcount;
    int64_t deadline_ms; /* 0: no deadline (accept) */
    int timer_armed;
    FreyaTcpWait *wait;
    /* Borrowed stream or listener (read, write, accept). */
    int64_t handle;
    uint64_t generation;
    FreyaSocket sock;
    int borrowed;
    int64_t want; /* read byte count */
    char *data; /* write bytes, or the read buffer */
    size_t length;
    /* Connect. */
    char *host;
    int64_t port;
    FreyaWork *resolve_work;
    int resolve_queued;
    int resolve_done;
    int resolve_ok;
    char *resolve_error;
    FreyaResolvedAddress *addresses;
    size_t address_count;
    size_t address_at;
    FreyaSocket connect_sock;
    int connecting;
    int last_os_code;
};

static void tcp_state_release(void *argument) {
    TcpState *state = (TcpState *)argument;
    int last;
    freya_mutex_lock(&state->mutex);
    last = --state->refcount == 0;
    freya_mutex_unlock(&state->mutex);
    if (!last) {
        return;
    }
    free(state->data);
    free(state->host);
    free(state->resolve_error);
    free(state->addresses);
    freya_mutex_destroy(&state->mutex);
    free(state);
}

static const char *tcp_operation_name(int primitive) {
    switch (primitive) {
    case FREYA_PRIM_TCP_READ:
    case FREYA_PRIM_TCP_READ_BYTES:
        return "tcp read";
    case FREYA_PRIM_TCP_WRITE:
    case FREYA_PRIM_TCP_WRITE_BYTES:
        return "tcp write";
    case FREYA_PRIM_TCP_ACCEPT:
        return "tcp accept";
    default:
        return "tcp connect";
    }
}

/* Tears the operation down exactly once and releases the
   slot reference. The wait finishes before the borrow
   releases, so the poll handle stops before the descriptor
   can close; a connect socket that never reached the table
   closes here. Resolution work still queued or running is
   cancelled and detached: its after callback releases the
   work reference to the state. */
static void tcp_state_teardown(TcpState *state) {
    FreyaVm *vm = state->vm;
    freya_vm_reactor_tcp_untrack(vm, state);
    if (state->timer_armed) {
        state->timer_armed = 0;
        freya_vm_reactor_timer_cancel(vm, state->future);
    }
    if (state->wait != NULL) {
        freya_vm_reactor_tcp_wait_finish(state->wait);
        state->wait = NULL;
    }
    if (state->resolve_work != NULL) {
        freya_vm_reactor_work_cancel(state->resolve_work);
        freya_vm_reactor_work_release(state->resolve_work);
        state->resolve_work = NULL;
    }
    if (state->connecting) {
        state->connecting = 0;
        freya_net_close(state->connect_sock);
        state->connect_sock = FREYA_INVALID_SOCKET;
    }
    if (state->borrowed) {
        state->borrowed = 0;
        freya_tcp_async_release(state->handle,
                                state->generation);
    }
    state->future.array->items[SLOT_AUX] = freya_value_void();
    tcp_state_release(state); /* the slot reference */
}

static int tcp_complete(TcpState *state, FreyaValue result) {
    FreyaVm *vm = state->vm;
    FreyaValue future = state->future;
    tcp_state_teardown(state);
    freya_vm_future_complete(vm, future, result);
    return 1;
}

static int tcp_complete_failure(TcpState *state,
                                const char *message) {
    FreyaValue result = freya_vm_result_value(
        state->vm, state->enum_index, 0,
        freya_value_string(message, strlen(message)));
    return tcp_complete(state, result);
}

static int tcp_complete_success(TcpState *state,
                                FreyaValue payload) {
    FreyaValue result = freya_vm_result_value(
        state->vm, state->enum_index, 1, payload);
    return tcp_complete(state, result);
}

/* Detach at VM destroy: tear down without completing the
   future, while the heap is whole. */
static void tcp_state_detach(void *argument) {
    tcp_state_teardown((TcpState *)argument);
}

void freya_vm_tcp_async_cancel(FreyaVm *vm, FreyaValue future) {
    FreyaValue aux = future.array->items[SLOT_AUX];
    if (aux.kind == FREYA_TYPE_PTR) {
        tcp_state_teardown((TcpState *)freya_value_as_ptr(aux));
    } else {
        future.array->items[SLOT_AUX] = freya_value_void();
        freya_value_release(aux);
    }
    freya_vm_future_fail(vm, future, "task cancelled", 1);
}

/* Arms the deadline timer once. The timer callback only
   enqueues the future; the poll that follows observes the
   expired deadline and completes the timeout Failure. */
static int tcp_arm_timer(TcpState *state) {
    if (state->deadline_ms == 0 || state->timer_armed) {
        return 1;
    }
    if (!freya_vm_reactor_timer_start(state->vm, state->future,
                                      state->deadline_ms)) {
        return 0;
    }
    state->timer_armed = 1;
    return 1;
}

/* Ensures a readiness wait on sock. Returns 1 waiting, 0
   with the operation already completed as a Failure. */
static int tcp_ensure_wait(TcpState *state, FreyaSocket sock,
                           int64_t handle_key, int events) {
    const char *error = NULL;
    if (state->wait != NULL) {
        return 1;
    }
    if (!tcp_arm_timer(state)) {
        tcp_complete_failure(state, "could not start a timer");
        return 0;
    }
    state->wait = freya_vm_reactor_tcp_wait_start(
        state->vm, state->future, (uint64_t)(uintptr_t)sock,
        handle_key, events, state, tcp_state_detach, &error);
    if (state->wait == NULL) {
        tcp_complete_failure(state, error);
        return 0;
    }
    return 1;
}

static int tcp_deadline_passed(TcpState *state) {
    return state->deadline_ms != 0 &&
           freya_now_ms() >= state->deadline_ms;
}

/* Resolution work on the threadpool: c-ares only, never
   Freya values. The error text is thread-local in the net
   layer, so it is copied before returning. */
static void tcp_resolve_work(void *argument) {
    TcpState *state = (TcpState *)argument;
    FreyaResolvedAddress *list = NULL;
    size_t count = 0;
    int is_literal = 0;
    const char *error = NULL;
    int ok = freya_net_resolve_addresses(
        state->host, state->port, state->deadline_ms, &list,
        &count, &is_literal, &error);
    char *error_copy = NULL;
    if (!ok && error != NULL) {
        size_t length = strlen(error) + 1;
        error_copy = (char *)freya_xrealloc(NULL, length);
        memcpy(error_copy, error, length);
    }
    freya_mutex_lock(&state->mutex);
    state->resolve_ok = ok;
    state->resolve_error = error_copy;
    state->addresses = list;
    state->address_count = count;
    state->resolve_done = 1;
    freya_mutex_unlock(&state->mutex);
}

static int tcp_poll_connect(TcpState *state) {
    /* Validation first, with the synchronous connect text. */
    if (state->host == NULL || state->host[0] == '\0' ||
        state->port < 1 || state->port > 65535) {
        return tcp_complete_failure(
            state,
            freya_net_error_format(
                "tcp connect to %s:%lld failed: host must be "
                "non-empty and port must be in 1..65535",
                state->host == NULL ? "(null)" : state->host,
                (long long)state->port));
    }
    if (!state->resolve_done && !state->resolve_queued) {
        if (freya_net_host_is_literal(state->host, state->port)) {
            /* A literal resolves locally: no network, no
               threadpool, no queue failure to report. */
            tcp_resolve_work(state);
        } else {
            const char *error = NULL;
            if (!tcp_arm_timer(state)) {
                return tcp_complete_failure(
                    state, "could not start a timer");
            }
            freya_mutex_lock(&state->mutex);
            state->refcount++; /* the queued-work reference */
            freya_mutex_unlock(&state->mutex);
            if (!freya_vm_reactor_queue_work(
                    state->vm, state->future, tcp_resolve_work,
                    tcp_state_release, state,
                    &state->resolve_work, &error)) {
                tcp_state_release(state); /* the work reference */
                return tcp_complete_failure(state, error);
            }
            state->resolve_queued = 1;
            return 0;
        }
    }
    if (!state->resolve_done) {
        int done;
        freya_mutex_lock(&state->mutex);
        done = state->resolve_done;
        freya_mutex_unlock(&state->mutex);
        if (!done) {
            if (tcp_deadline_passed(state)) {
                /* Queued behind a saturated pool past the
                   deadline, or resolution itself overran:
                   the synchronous timeout text, and the
                   teardown cancels the queued work so it
                   never runs. */
                return tcp_complete_failure(
                    state, "dns resolution timeout exceeded");
            }
            return 0;
        }
        state->resolve_done = 1;
    }
    if (state->resolve_work != NULL) {
        /* The after callback already enqueued this future;
           the slot reference to the work glue ends here. */
        freya_vm_reactor_work_release(state->resolve_work);
        state->resolve_work = NULL;
    }
    if (!state->resolve_ok) {
        return tcp_complete_failure(
            state,
            state->resolve_error != NULL
                ? state->resolve_error
                : "cannot resolve host");
    }
    for (;;) {
        if (!state->connecting) {
            int started;
            int os_code = 0;
            if (state->address_at >= state->address_count) {
                return tcp_complete_failure(
                    state,
                    freya_tcp_connect_failure(
                        state->host, state->port,
                        state->last_os_code,
                        tcp_deadline_passed(state)));
            }
            if (tcp_deadline_passed(state)) {
                return tcp_complete_failure(
                    state, "connect timeout exceeded");
            }
            started = freya_net_connect_start(
                &state->addresses[state->address_at],
                &state->connect_sock, &os_code);
            state->address_at++;
            if (started < 0) {
                state->last_os_code = os_code;
                continue;
            }
            state->connecting = 1;
            if (started == 1) {
                int64_t handle = 0;
                const char *error = NULL;
                state->connecting = 0;
                if (!freya_tcp_store_connected(
                        state->connect_sock, state->host,
                        state->port, &handle, &error)) {
                    freya_net_close(state->connect_sock);
                    state->connect_sock =
                        FREYA_INVALID_SOCKET;
                    return tcp_complete_failure(state, error);
                }
                state->connect_sock = FREYA_INVALID_SOCKET;
                return tcp_complete_success(
                    state, freya_value_integer(handle));
            }
            if (!tcp_ensure_wait(state, state->connect_sock, 0,
                                 2)) {
                return 1;
            }
            return 0;
        }
        /* In progress. Only readiness settles a connect: a
           connecting socket and a connected one both report
           no socket error, so the check runs when the poll
           callback fired, and the deadline bounds the wait
           otherwise. Readiness winning the race against the
           deadline reports the connect result, as the
           synchronous wait does. */
        if (freya_vm_reactor_tcp_wait_take_ready(state->wait)) {
            int os_code = 0;
            if (freya_net_connect_check(state->connect_sock,
                                        &os_code)) {
                int64_t handle = 0;
                const char *error = NULL;
                state->connecting = 0;
                if (!freya_tcp_store_connected(
                        state->connect_sock, state->host,
                        state->port, &handle, &error)) {
                    freya_net_close(state->connect_sock);
                    state->connect_sock =
                        FREYA_INVALID_SOCKET;
                    return tcp_complete_failure(state, error);
                }
                state->connect_sock = FREYA_INVALID_SOCKET;
                return tcp_complete_success(
                    state, freya_value_integer(handle));
            }
            state->last_os_code = os_code;
            if (state->wait != NULL) {
                freya_vm_reactor_tcp_wait_finish(state->wait);
                state->wait = NULL;
            }
            freya_net_close(state->connect_sock);
            state->connect_sock = FREYA_INVALID_SOCKET;
            state->connecting = 0;
            continue;
        }
        if (tcp_deadline_passed(state)) {
            return tcp_complete_failure(
                state, "connect timeout exceeded");
        }
        return 0;
    }
}

static int tcp_poll_read(TcpState *state) {
    size_t got = 0;
    int os_code = 0;
    int attempted;
    if (!freya_tcp_async_still_open(state->handle,
                                    state->generation)) {
        return tcp_complete_failure(
            state, freya_tcp_stale_failure("tcp read", "stream",
                                           state->handle));
    }
    attempted = freya_tcp_try_read(state->sock, state->data,
                                   (size_t)state->want, &got,
                                   &os_code);
    if (attempted > 0) {
        if (state->primitive == FREYA_PRIM_TCP_READ_BYTES) {
            FreyaValue array = freya_value_array(got);
            size_t i;
            for (i = 0; i < got; i++) {
                array.array->items[i] = freya_value_integer(
                    (unsigned char)state->data[i]);
            }
            return tcp_complete_success(state, array);
        }
        return tcp_complete_success(
            state, freya_value_string(state->data, got));
    }
    if (attempted < 0) {
        return tcp_complete_failure(
            state,
            freya_tcp_read_failure(state->sock, os_code, 0));
    }
    if (tcp_deadline_passed(state)) {
        return tcp_complete_failure(
            state,
            freya_tcp_read_failure(state->sock, 0, 1));
    }
    if (!tcp_ensure_wait(state, state->sock, state->handle, 1)) {
        return 1;
    }
    return 0;
}

static int tcp_poll_write(TcpState *state) {
    int64_t sent = 0;
    int os_code = 0;
    int attempted;
    if (!freya_tcp_async_still_open(state->handle,
                                    state->generation)) {
        return tcp_complete_failure(
            state, freya_tcp_stale_failure("tcp write", "stream",
                                           state->handle));
    }
    attempted = freya_tcp_try_write(state->sock, state->data,
                                    state->length, &sent,
                                    &os_code);
    if (attempted > 0) {
        return tcp_complete_success(
            state, freya_value_integer(sent));
    }
    if (attempted < 0) {
        return tcp_complete_failure(
            state,
            freya_tcp_write_failure(state->sock, os_code, 0));
    }
    if (tcp_deadline_passed(state)) {
        return tcp_complete_failure(
            state,
            freya_tcp_write_failure(state->sock, 0, 1));
    }
    if (!tcp_ensure_wait(state, state->sock, state->handle, 2)) {
        return 1;
    }
    return 0;
}

static int tcp_poll_accept(TcpState *state) {
    int64_t handle = 0;
    int os_code = 0;
    int attempted;
    if (!freya_tcp_async_still_open(state->handle,
                                    state->generation)) {
        return tcp_complete_failure(
            state, freya_tcp_stale_failure("tcp accept",
                                           "listener",
                                           state->handle));
    }
    attempted = freya_tcp_try_accept(state->sock, &handle,
                                     &os_code);
    if (attempted > 0) {
        return tcp_complete_success(
            state, freya_value_integer(handle));
    }
    if (attempted < 0) {
        return tcp_complete_failure(
            state, freya_tcp_accept_failure(os_code));
    }
    if (!tcp_ensure_wait(state, state->sock, state->handle, 1)) {
        return 1;
    }
    return 0;
}

/* Creates the operation state from the argument array the
   dispatch packed, replacing it in the aux slot. Validation
   that needs no socket (write_bytes range) runs before the
   borrow, and validation the synchronous form orders after
   the handle lookup (read byte count) runs after it, so a
   doubly-invalid call fails with the same message in both
   forms. Returns NULL with the operation already completed
   as a Failure, or the state to poll. */
static TcpState *tcp_state_create(FreyaVm *vm, FreyaValue future,
                                  FreyaValue aux) {
    TcpState *state =
        (TcpState *)freya_xrealloc(NULL, sizeof *state);
    int primitive =
        (int)future.array->items[SLOT_PRIMITIVE].integer_value;
    memset(state, 0, sizeof *state);
    freya_mutex_init(&state->mutex);
    state->vm = vm;
    state->future = future;
    state->primitive = primitive;
    state->enum_index =
        (size_t)future.array->items[SLOT_ENUM_INDEX].integer_value;
    state->refcount = 1; /* the future slot */
    state->sock = FREYA_INVALID_SOCKET;
    state->connect_sock = FREYA_INVALID_SOCKET;
    if (primitive != FREYA_PRIM_TCP_ACCEPT) {
        state->deadline_ms =
            freya_now_ms() + tcp_timeout_ms();
    }
    future.array->items[SLOT_AUX] = freya_value_ptr(state);
    freya_vm_reactor_tcp_track(vm, state, tcp_state_detach);

    if (primitive == FREYA_PRIM_TCP_CONNECT) {
        state->host = freya_net_string_copy(aux.array->items[0]);
        state->port = aux.array->items[1].integer_value;
        freya_value_release(aux);
        return state;
    }
    state->handle = aux.array->items[0].integer_value;
    if (primitive == FREYA_PRIM_TCP_READ ||
        primitive == FREYA_PRIM_TCP_READ_BYTES) {
        state->want = aux.array->items[1].integer_value;
    } else if (primitive == FREYA_PRIM_TCP_WRITE) {
        FreyaValue text = aux.array->items[1];
        state->length = text.string->length;
        state->data = (char *)freya_xrealloc(
            NULL, state->length == 0 ? 1 : state->length);
        memcpy(state->data, text.string->data, state->length);
    } else if (primitive == FREYA_PRIM_TCP_WRITE_BYTES) {
        FreyaValue bytes = aux.array->items[1];
        size_t i;
        state->length = bytes.array->length;
        state->data = (char *)freya_xrealloc(
            NULL, state->length == 0 ? 1 : state->length);
        for (i = 0; i < state->length; i++) {
            int64_t byte = bytes.array->items[i].integer_value;
            if (byte < 0 || byte > 255) {
                freya_value_release(aux);
                tcp_complete_failure(
                    state, "byte value out of range 0..255");
                return NULL;
            }
            state->data[i] = (char)byte;
        }
    }
    freya_value_release(aux);
    {
        const char *error = NULL;
        const char *kind =
            primitive == FREYA_PRIM_TCP_ACCEPT ? "listener"
                                               : "stream";
        if (!freya_tcp_async_borrow(
                state->handle, tcp_operation_name(primitive),
                kind, &state->sock, &state->generation,
                &error)) {
            tcp_complete_failure(state, error);
            return NULL;
        }
        state->borrowed = 1;
    }
    if ((primitive == FREYA_PRIM_TCP_READ ||
         primitive == FREYA_PRIM_TCP_READ_BYTES) &&
        (state->want < 0 || state->want > 1048576)) {
        tcp_complete_failure(
            state,
            freya_net_error_format(
                "tcp read failed: byte count %lld is outside "
                "0..1048576",
                (long long)state->want));
        return NULL;
    }
    if (primitive == FREYA_PRIM_TCP_READ ||
        primitive == FREYA_PRIM_TCP_READ_BYTES) {
        state->data = (char *)freya_xrealloc(
            NULL, state->want == 0 ? 1 : (size_t)state->want);
    }
    return state;
}

int freya_vm_tcp_async_poll(FreyaVm *vm, FreyaValue future,
                            FreyaSpan span) {
    FreyaValue aux = future.array->items[SLOT_AUX];
    TcpState *state;
    (void)span;
    if (aux.kind == FREYA_TYPE_ARRAY) {
        state = tcp_state_create(vm, future, aux);
        if (state == NULL) {
            return 1;
        }
    } else {
        state = (TcpState *)freya_value_as_ptr(aux);
    }
    switch (state->primitive) {
    case FREYA_PRIM_TCP_CONNECT:
        return tcp_poll_connect(state);
    case FREYA_PRIM_TCP_READ:
    case FREYA_PRIM_TCP_READ_BYTES:
        return tcp_poll_read(state);
    case FREYA_PRIM_TCP_WRITE:
    case FREYA_PRIM_TCP_WRITE_BYTES:
        return tcp_poll_write(state);
    case FREYA_PRIM_TCP_ACCEPT:
        return tcp_poll_accept(state);
    default:
        return tcp_complete_failure(state,
                                    "invalid tcp operation");
    }
}
