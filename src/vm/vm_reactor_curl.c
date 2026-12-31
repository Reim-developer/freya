#define _POSIX_C_SOURCE 200809L

#include "vm/reactor_internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "net/http_internal.h"
#include "vm/platform.h"

/* curl multi_socket readiness for async HTTPS
 * (vm_https_async.c owns the operation state and the
 * Result semantics; http_curl.c owns libcurl and the
 * transfer policy; this file owns only readiness).
 *
 * One libcurl multi handle per reactor, shared by every
 * async transfer on the VM, so concurrent transfers are
 * bounded by sockets, never by the threadpool: async
 * HTTPS does not queue on uv_queue_work and a saturated
 * pool cannot delay it. libcurl names the sockets it
 * wants watched through its socket callback, mapped here
 * to one uv_poll handle per socket lifetime, and its next
 * timeout through its timer callback, mapped to the
 * reactor's one uv_timer armed at the earliest of that
 * timeout and every transfer's Freya policy deadline
 * (read inactivity, total). Resolution stays libcurl's,
 * inside the transfer. Callbacks only drive libcurl and
 * enqueue finished futures: no callback runs Freya code
 * and none completes an operation, so cancellation racing
 * readiness resolves by scheduler poll order on the loop
 * thread, never inside libuv or libcurl.
 *
 * A wait retains its future, a GC root like the timer,
 * work, and tcp glue, and counts as pending io for
 * deadlock detection until it finishes, is cancelled, or
 * is detached at VM destroy, releasing the future exactly
 * once on the loop thread. Cancellation and destroy
 * remove the easy handle from the multi handle for real:
 * libcurl closes its sockets and no callback for the
 * transfer fires again. A poll entry closes on remove
 * interest and never outlives its socket: a later socket
 * may reuse the same value, but on Windows uv_poll_init
 * captures that socket's base handle and a stopped entry
 * may still hold submitted poll requests whose event mask
 * suppresses a fresh submission, so reusing the entry
 * watches the dead socket and the new transfer waits for
 * libcurl's connect timeout instead of readiness (the
 * regression 156 Windows flake: a slow drip inside its
 * read deadline failed as "connect timeout exceeded").
 * Closing is safe for a fresh entry on the same value:
 * uv_close stops the old watcher synchronously, clearing
 * the one-watcher-per-descriptor slot on POSIX, and the
 * fresh entry resolves the new socket's base handle on
 * Windows. Live entries and the timer close at reactor
 * destroy, before the destroy walk, so the walk never
 * mistakes them for timer or tcp glue.
 */

struct FreyaCurlPoll {
    uv_poll_t poll;
    FreyaReactor *reactor;
    uint64_t socket_value;
    int events; /* armed interest: 1 readable, 2 writable */
    FreyaCurlPoll *next;
};

struct FreyaHttpsWait {
    FreyaReactor *reactor;
    FreyaVm *vm; /* loop thread only */
    FreyaValue future; /* owned; released exactly once */
    FreyaHttpTransfer *transfer;
    void *argument;
    FreyaHttpsDetachFn detach;
    int accounted; /* pending-io already settled */
    FreyaHttpsWait *next;
};

static void https_timer_callback(uv_timer_t *timer);

static void https_rearm_timer(FreyaReactor *reactor) {
    FreyaHttpsWait *wait;
    int64_t deadline = reactor->http_curl_deadline_ms;
    int64_t now;
    if (!reactor->http_timer_init) {
        return;
    }
    for (wait = reactor->https_waits; wait != NULL;
         wait = wait->next) {
        int64_t policy =
            freya_http_transfer_policy_deadline_ms(
                wait->transfer);
        if (policy > 0 &&
            (deadline == 0 || policy < deadline)) {
            deadline = policy;
        }
    }
    if (deadline == 0) {
        uv_timer_stop(&reactor->http_timer);
        return;
    }
    now = freya_now_ms();
    uv_timer_start(&reactor->http_timer,
                   https_timer_callback,
                   deadline > now
                       ? (uint64_t)(deadline - now)
                       : 0,
                   0);
}

/* After every libcurl drive: expire policy deadlines for
   real (the handle leaves the multi handle at once, as
   the synchronous poll loop abandons it), enqueue every
   finished future for the scheduler to complete, and
   rearm the one timer. Enqueue only: no Freya code and
   no completion logic runs inside a libuv or libcurl
   callback. */
static void https_after_action(FreyaReactor *reactor) {
    FreyaHttpsWait *wait;
    int64_t now = freya_now_ms();
    for (wait = reactor->https_waits; wait != NULL;
         wait = wait->next) {
        if (!freya_http_transfer_is_done(wait->transfer) &&
            freya_http_transfer_check_deadline(wait->transfer,
                                               now)) {
            freya_http_multi_remove(reactor->http_multi,
                                    wait->transfer);
        }
    }
    for (wait = reactor->https_waits; wait != NULL;
         wait = wait->next) {
        if (freya_http_transfer_is_done(wait->transfer)) {
            freya_vm_future_enqueue(wait->vm, wait->future);
        }
    }
    https_rearm_timer(reactor);
}

static void https_poll_callback(uv_poll_t *poll, int status,
                                int events) {
    FreyaCurlPoll *entry = (FreyaCurlPoll *)poll->data;
    FreyaReactor *reactor = entry->reactor;
    int ready = 0;
    if (status != 0 || (events & UV_DISCONNECT)) {
        ready = 3; /* let libcurl surface the real error */
    } else {
        if (events & UV_READABLE) {
            ready |= 1;
        }
        if (events & UV_WRITABLE) {
            ready |= 2;
        }
    }
    freya_http_multi_socket_action(reactor->http_multi,
                                   entry->socket_value, ready);
    https_after_action(reactor);
}

static void https_timer_callback(uv_timer_t *timer) {
    FreyaReactor *reactor = (FreyaReactor *)timer->data;
    freya_http_multi_timer_action(reactor->http_multi);
    https_after_action(reactor);
}

static void https_poll_close(uv_handle_t *handle) {
    free(handle->data);
}

/* Unlinks one poll entry and closes its handle: the entry
   ends with its socket lifetime, so no later socket that
   reuses the value can inherit its watcher. The close
   callback frees the entry. */
static void https_poll_entry_close(FreyaReactor *reactor,
                                   FreyaCurlPoll *entry) {
    FreyaCurlPoll **link;
    for (link = &reactor->http_polls; *link != NULL;
         link = &(*link)->next) {
        if (*link == entry) {
            *link = entry->next;
            break;
        }
    }
    entry->next = NULL;
    entry->events = 0;
    uv_poll_stop(&entry->poll);
    uv_close((uv_handle_t *)&entry->poll, https_poll_close);
}

/* libcurl socket interest: arm or rearm the uv_poll for
   this socket lifetime, or close it on remove interest.
   The entry arrives through libcurl's per-socket slot,
   never through a value lookup: a reused socket value is
   a new lifetime and gets a fresh entry. Returning 0
   fails the transfer that needed the socket, never a
   silent hang. */
static int https_socket_interest(void *context,
                                 uint64_t socket_value,
                                 int events,
                                 void **socket_data) {
    FreyaReactor *reactor = (FreyaReactor *)context;
    FreyaCurlPoll *entry = (FreyaCurlPoll *)*socket_data;
    if (events == 0) {
        if (entry != NULL) {
            https_poll_entry_close(reactor, entry);
        }
        *socket_data = NULL;
        return 1;
    }
    if (entry == NULL) {
        entry = (FreyaCurlPoll *)freya_xrealloc(NULL,
                                                sizeof *entry);
        memset(entry, 0, sizeof *entry);
        entry->reactor = reactor;
        entry->socket_value = socket_value;
        if (uv_poll_init_socket(&reactor->loop, &entry->poll,
                                (uv_os_sock_t)socket_value) !=
            0) {
            free(entry);
            return 0;
        }
        entry->poll.data = entry;
        entry->next = reactor->http_polls;
        reactor->http_polls = entry;
    }
    *socket_data = entry;
    if (events != entry->events) {
        int uv_events = UV_DISCONNECT;
        if (events & 1) {
            uv_events |= UV_READABLE;
        }
        if (events & 2) {
            uv_events |= UV_WRITABLE;
        }
        entry->events = events;
        if (uv_poll_start(&entry->poll, uv_events,
                          https_poll_callback) != 0) {
            entry->events = 0;
            return 0;
        }
    }
    return 1;
}

/* libcurl's next timeout: record it and rearm the one
   timer at the earliest deadline. -1 means libcurl needs
   no timer; a policy deadline may still arm it. */
static int https_timer_interest(void *context,
                                int64_t timeout_ms) {
    FreyaReactor *reactor = (FreyaReactor *)context;
    if (timeout_ms < 0) {
        reactor->http_curl_deadline_ms = 0;
    } else {
        reactor->http_curl_deadline_ms =
            freya_now_ms() + timeout_ms;
        if (reactor->http_curl_deadline_ms == 0) {
            reactor->http_curl_deadline_ms = 1;
        }
    }
    https_rearm_timer(reactor);
    return 1;
}

static int https_ensure_multi(FreyaReactor *reactor) {
    if (reactor->http_multi != NULL) {
        return 1;
    }
    if (uv_timer_init(&reactor->loop, &reactor->http_timer) !=
        0) {
        return 0;
    }
    reactor->http_timer.data = reactor;
    reactor->http_timer_init = 1;
    reactor->http_multi = freya_http_multi_new(
        https_socket_interest, https_timer_interest, reactor);
    if (reactor->http_multi == NULL) {
        return 0;
    }
    return 1;
}

/* Unlinks one wait and settles its accounting without
   releasing its future or transfer: finish, cancel, and
   destroy share the unlink, then each ends its own way. */
static void https_wait_unlink(FreyaHttpsWait *wait) {
    FreyaReactor *reactor = wait->reactor;
    FreyaHttpsWait **link;
    for (link = &reactor->https_waits; *link != NULL;
         link = &(*link)->next) {
        if (*link == wait) {
            *link = wait->next;
            break;
        }
    }
    wait->next = NULL;
    if (reactor->https_active > 0) {
        reactor->https_active--;
    }
    if (!wait->accounted) {
        wait->accounted = 1;
        if (reactor->pending_io > 0) {
            reactor->pending_io--;
        }
    }
}

int freya_vm_reactor_https_start(FreyaVm *vm, FreyaValue future,
                                 const FreyaHttpRequest *request,
                                 void *argument,
                                 FreyaHttpsDetachFn detach,
                                 FreyaHttpsWait **wait_out,
                                 FreyaHttpResult *early_result,
                                 const char **error_out) {
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    FreyaHttpTransfer *transfer = NULL;
    FreyaHttpsWait *wait;
    *wait_out = NULL;
    *error_out = NULL;
    memset(early_result, 0, sizeof *early_result);
    if (reactor == NULL || !https_ensure_multi(reactor)) {
        *error_out = "could not create the asynchronous reactor";
        return -1;
    }
    if (!freya_http_request_begin(request, &transfer,
                                  early_result)) {
        return 0; /* validation or setup Failure, final */
    }
    wait = (FreyaHttpsWait *)freya_xrealloc(NULL, sizeof *wait);
    memset(wait, 0, sizeof *wait);
    wait->reactor = reactor;
    wait->vm = vm;
    wait->future = freya_value_retain(future);
    wait->transfer = transfer;
    wait->argument = argument;
    wait->detach = detach;
    wait->next = reactor->https_waits;
    reactor->https_waits = wait;
    reactor->pending_io++;
    reactor->https_active++;
    if (vm->stats != NULL &&
        reactor->https_active >
            vm->stats->https_max_active_transfers) {
        vm->stats->https_max_active_transfers =
            reactor->https_active;
    }
    if (!freya_http_multi_add(reactor->http_multi, transfer)) {
        https_wait_unlink(wait);
        freya_value_release(wait->future);
        freya_http_transfer_free(transfer);
        free(wait);
        *error_out = "out of memory";
        return -1;
    }
    *wait_out = wait;
    /* Kick the transfer: resolution and connection start
       now, socket and timer interest arrive through the
       callbacks, and an immediate finish enqueues the
       future for the next scheduler turn. */
    freya_http_multi_timer_action(reactor->http_multi);
    https_after_action(reactor);
    return 1;
}

int freya_vm_reactor_https_is_done(FreyaHttpsWait *wait) {
    return freya_http_transfer_is_done(wait->transfer);
}

void freya_vm_reactor_https_take_result(
    FreyaHttpsWait *wait, FreyaHttpResult *result) {
    FreyaReactor *reactor = wait->reactor;
    FreyaValue future;
    https_wait_unlink(wait);
    freya_http_multi_remove(reactor->http_multi,
                            wait->transfer);
    freya_http_transfer_finish(wait->transfer, result);
    future = wait->future;
    wait->future = freya_value_void();
    freya_value_release(future);
    free(wait);
    https_rearm_timer(reactor);
}

void freya_vm_reactor_https_cancel(FreyaHttpsWait *wait) {
    FreyaReactor *reactor = wait->reactor;
    FreyaValue future;
    https_wait_unlink(wait);
    /* Real cancellation: removing the handle closes the
       sockets mid-transfer; nothing is discarded later
       because nothing keeps running. */
    freya_http_multi_remove(reactor->http_multi,
                            wait->transfer);
    freya_http_transfer_free(wait->transfer);
    future = wait->future;
    wait->future = freya_value_void();
    freya_value_release(future);
    free(wait);
    https_rearm_timer(reactor);
}

/* VM destroy with transfers in flight: remove every
   handle (libcurl closes its sockets), detach each
   operation state while the heap is whole, release each
   future exactly once, then close the timer and live
   poll entries before the destroy walk. Nothing waits
   for a transfer and nothing touches the VM after. */
void freya_vm_reactor_https_destroy(FreyaReactor *reactor) {
    while (reactor->https_waits != NULL) {
        FreyaHttpsWait *wait = reactor->https_waits;
        FreyaValue future;
        https_wait_unlink(wait);
        if (reactor->http_multi != NULL) {
            freya_http_multi_remove(reactor->http_multi,
                                    wait->transfer);
        }
        freya_http_transfer_free(wait->transfer);
        if (wait->detach != NULL) {
            wait->detach(wait->argument);
        }
        future = wait->future;
        wait->future = freya_value_void();
        freya_value_release(future);
        free(wait);
    }
    if (reactor->http_multi != NULL) {
        freya_http_multi_free(reactor->http_multi);
        reactor->http_multi = NULL;
    }
    reactor->http_curl_deadline_ms = 0;
    if (reactor->http_timer_init) {
        reactor->http_timer_init = 0;
        uv_timer_stop(&reactor->http_timer);
        uv_close((uv_handle_t *)&reactor->http_timer, NULL);
    }
    while (reactor->http_polls != NULL) {
        https_poll_entry_close(reactor, reactor->http_polls);
    }
}
