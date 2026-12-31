#define _POSIX_C_SOURCE 200809L

#include "vm/reactor_internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"

/* uv_poll readiness for async TCP (vm_tcp_async.c owns the
 * operation state machines and the Result semantics; this
 * file owns only readiness).
 *
 * One uv_poll handle per socket per reactor, multiplexing
 * every wait on that socket: libuv forbids multiple active
 * poll handles for one socket, and the full-duplex shape
 * waits to read and to write on one stream at once, so the
 * interest mask is the union of the waits and each callback
 * marks the waits whose interest fired. Readiness is
 * level-triggered and may be spurious, so the operation
 * always attempts its nonblocking call and re-waits on
 * would-block; the callback only marks waits ready and
 * enqueues their futures. No callback runs Freya code and
 * none completes an operation, so cancellation racing
 * readiness resolves by scheduler poll order on the loop
 * thread, never inside libuv.
 *
 * A wait retains its future, a GC root like the timer and
 * work glue, and counts as pending io for deadlock
 * detection until it finishes. Finishing (completion,
 * cancellation, or VM destroy detach) unlinks the wait,
 * settles the accounting, releases the future exactly once
 * on the loop thread, and closes the poll handle when its
 * last wait leaves, before the caller releases its socket
 * borrow: the descriptor is therefore never closed while
 * an active poll handle watches it, which libuv forbids.
 * The entry never outlives its waits: a later socket may
 * reuse the same value, but on Windows uv_poll_init
 * captures that socket's base handle and a stopped entry
 * may still hold submitted poll requests whose event mask
 * suppresses a fresh submission, so a cached entry would
 * watch the dead socket and the new wait would hang until
 * its deadline (the same lifetime rule as the curl
 * reactor, vm_reactor_curl.c). Closing is safe for a
 * fresh entry on the same value or the same live socket:
 * uv_close stops the old watcher synchronously, clearing
 * the one-watcher-per-descriptor slot on POSIX, and the
 * fresh entry resolves the socket's base handle on
 * Windows.
 *
 * Closing a stream or listener from any thread wakes the
 * reactors waiting on its handle through a process-wide
 * registry of poll entries: the net layer has already shut
 * the socket down and deferred the actual close to the
 * last borrow release, and the wake makes the pending
 * operation observe the closed handle promptly instead of
 * at its deadline. The registry lock serializes against
 * entry unlink at finish and destroy, and each entry holds
 * a reactor reference, so a wake never touches a dead
 * reactor or a freed entry.
 */

struct FreyaTcpWait {
    FreyaReactor *reactor;
    FreyaVm *vm; /* loop thread only */
    FreyaValue future; /* owned; released exactly once at
                          finish or destroy detach */
    FreyaTcpPoll *poll;
    int64_t handle_key;
    int events; /* 1 readable, 2 writable */
    int accounted; /* pending-io already settled */
    int ready; /* poll callback fired since last take */
    void *argument;
    FreyaTcpDetachFn detach;
    FreyaTcpWait *next_in_poll;
    FreyaTcpWait *next_in_reactor;
};

struct FreyaTcpTrack {
    void *argument;
    FreyaTcpDetachFn detach;
    FreyaTcpTrack *next;
};

struct FreyaTcpPoll {
    uv_poll_t poll;
    FreyaReactor *reactor; /* held reference */
    uint64_t socket_value;
    int events; /* armed union of waiter interest */
    int closing; /* stop and close already issued */
    FreyaTcpWait *waits;
    FreyaTcpPoll *next_in_reactor;
    FreyaTcpPoll *next_in_registry;
};

/* Process-wide registry of live poll entries, for close
   notification from any thread. Entries unlink here before
   their poll handle stops, so notification only ever wakes
   reactors whose entries are still armed. */
static uv_once_t registry_once = UV_ONCE_INIT;
static uv_mutex_t registry_lock;
static FreyaTcpPoll *registry;

static void registry_init(void) {
    uv_mutex_init(&registry_lock);
}

static void registry_add(FreyaTcpPoll *entry) {
    uv_once(&registry_once, registry_init);
    uv_mutex_lock(&registry_lock);
    entry->next_in_registry = registry;
    registry = entry;
    uv_mutex_unlock(&registry_lock);
}

static void registry_remove(FreyaTcpPoll *entry) {
    FreyaTcpPoll **link;
    uv_once(&registry_once, registry_init);
    uv_mutex_lock(&registry_lock);
    for (link = &registry; *link != NULL;
         link = &(*link)->next_in_registry) {
        if (*link == entry) {
            *link = entry->next_in_registry;
            break;
        }
    }
    entry->next_in_registry = NULL;
    uv_mutex_unlock(&registry_lock);
}

void freya_vm_reactor_tcp_close_notify(int64_t handle) {
    FreyaTcpPoll *entry;
    if (handle == 0) {
        return;
    }
    uv_once(&registry_once, registry_init);
    uv_mutex_lock(&registry_lock);
    for (entry = registry; entry != NULL;
         entry = entry->next_in_registry) {
        FreyaTcpWait *wait;
        for (wait = entry->waits; wait != NULL;
             wait = wait->next_in_poll) {
            if (wait->handle_key == handle) {
                /* Serialized against destroy by the reactor
                   mutex inside the wake; the entry holds a
                   reactor reference, so the reactor outlives
                   this call. The scheduler turn after the
                   wake polls the operation, which observes
                   the closed handle and fails. */
                freya_vm_reactor_wake(entry->reactor);
                break;
            }
        }
    }
    uv_mutex_unlock(&registry_lock);
}

static void tcp_poll_callback(uv_poll_t *poll, int status,
                              int events) {
    FreyaTcpPoll *entry = (FreyaTcpPoll *)poll->data;
    FreyaTcpWait *wait;
    (void)status;
    /* Mark and enqueue only. An error status enqueues every
       wait: the operation attempt that follows surfaces the
       real socket error, or the closed handle, in its own
       Result text. */
    for (wait = entry->waits; wait != NULL;
         wait = wait->next_in_poll) {
        int fired = status != 0 ||
                    (events & UV_READABLE && wait->events & 1) ||
                    (events & UV_WRITABLE && wait->events & 2) ||
                    (events & UV_DISCONNECT);
        if (fired) {
            wait->ready = 1;
            freya_vm_future_enqueue(wait->vm, wait->future);
        }
    }
}

void freya_vm_reactor_tcp_poll_close(uv_handle_t *handle) {
    FreyaTcpPoll *entry = (FreyaTcpPoll *)handle->data;
    if (entry == NULL) {
        return;
    }
    freya_vm_reactor_release(entry->reactor);
    free(entry);
}

/* Unlinks one poll entry and closes its handle: the entry
   ends with its last wait, so no later socket that reuses
   the value can inherit its watcher. The entry unlinks
   from the reactor and the registry before the close, so
   no new wait joins a closing entry and no close
   notification touches it; the close callback frees it
   and releases its reactor reference. */
static void tcp_poll_entry_close(FreyaTcpPoll *entry) {
    FreyaTcpPoll **link;
    if (entry->closing) {
        return;
    }
    entry->closing = 1;
    for (link = &entry->reactor->tcp_polls; *link != NULL;
         link = &(*link)->next_in_reactor) {
        if (*link == entry) {
            *link = entry->next_in_reactor;
            break;
        }
    }
    entry->next_in_reactor = NULL;
    registry_remove(entry);
    entry->events = 0;
    uv_poll_stop(&entry->poll);
    uv_close((uv_handle_t *)&entry->poll,
             freya_vm_reactor_tcp_poll_close);
}

/* Recomputes the armed interest from the waits and closes
   the poll handle when none remain. Loop thread only. */
static void tcp_poll_rearm(FreyaTcpPoll *entry) {
    FreyaTcpWait *wait;
    int events = 0;
    if (entry->closing) {
        return;
    }
    for (wait = entry->waits; wait != NULL;
         wait = wait->next_in_poll) {
        events |= wait->events;
    }
    if (events == 0) {
        tcp_poll_entry_close(entry);
        return;
    }
    if (events != entry->events) {
        int uv_events = 0;
        if (events & 1) {
            uv_events |= UV_READABLE;
        }
        if (events & 2) {
            uv_events |= UV_WRITABLE;
        }
        /* Disconnect is reported where the platform supports
           it and ignored where it does not; a hangup also
           reads as readable, so the operation attempt sees
           end of stream or the reset either way. */
        uv_events |= UV_DISCONNECT;
        entry->events = events;
        uv_poll_start(&entry->poll, uv_events,
                      tcp_poll_callback);
    }
}

FreyaTcpWait *freya_vm_reactor_tcp_wait_start(
    FreyaVm *vm, FreyaValue future, uint64_t socket_value,
    int64_t handle_key, int events, void *argument,
    FreyaTcpDetachFn detach, const char **error_out) {
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    FreyaTcpPoll *entry = NULL;
    FreyaTcpWait *wait;
    if (reactor == NULL) {
        *error_out = "could not create the asynchronous reactor";
        return NULL;
    }
    for (entry = reactor->tcp_polls; entry != NULL;
         entry = entry->next_in_reactor) {
        if (!entry->closing &&
            entry->socket_value == socket_value) {
            break;
        }
    }
    if (entry == NULL) {
        entry = (FreyaTcpPoll *)freya_xrealloc(NULL,
                                               sizeof *entry);
        memset(entry, 0, sizeof *entry);
        entry->reactor = reactor;
        freya_vm_reactor_retain(reactor);
        entry->socket_value = socket_value;
        if (uv_poll_init_socket(&reactor->loop, &entry->poll,
                                (uv_os_sock_t)socket_value) != 0) {
            freya_vm_reactor_release(reactor);
            free(entry);
            *error_out = "could not watch the socket for "
                         "readiness";
            return NULL;
        }
        entry->poll.data = entry;
        entry->next_in_reactor = reactor->tcp_polls;
        reactor->tcp_polls = entry;
        registry_add(entry);
    }
    wait = (FreyaTcpWait *)freya_xrealloc(NULL, sizeof *wait);
    memset(wait, 0, sizeof *wait);
    wait->reactor = reactor;
    wait->vm = vm;
    wait->future = freya_value_retain(future);
    wait->poll = entry;
    wait->handle_key = handle_key;
    wait->events = events;
    wait->argument = argument;
    wait->detach = detach;
    /* The registry lock also guards the waits list, which
       close notification traverses from any thread. */
    uv_once(&registry_once, registry_init);
    uv_mutex_lock(&registry_lock);
    wait->next_in_poll = entry->waits;
    entry->waits = wait;
    uv_mutex_unlock(&registry_lock);
    wait->next_in_reactor = reactor->tcp_waits;
    reactor->tcp_waits = wait;
    reactor->pending_io++;
    tcp_poll_rearm(entry);
    return wait;
}

/* Unlinks one wait and settles its accounting without
   releasing its future: finish and destroy share the
   unlink, then each releases the future its own way. */
static void tcp_wait_unlink(FreyaTcpWait *wait) {
    FreyaReactor *reactor = wait->reactor;
    FreyaTcpPoll *entry = wait->poll;
    FreyaTcpWait **link;
    uv_once(&registry_once, registry_init);
    uv_mutex_lock(&registry_lock);
    for (link = &entry->waits; *link != NULL;
         link = &(*link)->next_in_poll) {
        if (*link == wait) {
            *link = wait->next_in_poll;
            break;
        }
    }
    wait->next_in_poll = NULL;
    uv_mutex_unlock(&registry_lock);
    for (link = &reactor->tcp_waits; *link != NULL;
         link = &(*link)->next_in_reactor) {
        if (*link == wait) {
            *link = wait->next_in_reactor;
            break;
        }
    }
    wait->next_in_reactor = NULL;
    if (!wait->accounted) {
        wait->accounted = 1;
        if (reactor->pending_io > 0) {
            reactor->pending_io--;
        }
    }
    tcp_poll_rearm(entry);
}

int freya_vm_reactor_tcp_wait_take_ready(FreyaTcpWait *wait) {
    int ready = wait != NULL && wait->ready;
    if (wait != NULL) {
        wait->ready = 0;
    }
    return ready;
}

void freya_vm_reactor_tcp_wait_finish(FreyaTcpWait *wait) {
    FreyaValue future;
    if (wait == NULL) {
        return;
    }
    tcp_wait_unlink(wait);
    future = wait->future;
    wait->future = freya_value_void();
    freya_value_release(future);
    free(wait);
}

void freya_vm_reactor_tcp_track(FreyaVm *vm, void *argument,
                                FreyaTcpDetachFn detach) {
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    FreyaTcpTrack *track;
    if (reactor == NULL) {
        return;
    }
    track = (FreyaTcpTrack *)freya_xrealloc(NULL, sizeof *track);
    track->argument = argument;
    track->detach = detach;
    track->next = reactor->tcp_tracks;
    reactor->tcp_tracks = track;
}

static void tcp_track_remove(FreyaReactor *reactor,
                             void *argument) {
    FreyaTcpTrack **link;
    for (link = &reactor->tcp_tracks; *link != NULL;
         link = &(*link)->next) {
        if ((*link)->argument == argument) {
            FreyaTcpTrack *track = *link;
            *link = track->next;
            free(track);
            return;
        }
    }
}

void freya_vm_reactor_tcp_untrack(FreyaVm *vm, void *argument) {
    if (vm->reactor != NULL) {
        tcp_track_remove(vm->reactor, argument);
    }
}

void freya_vm_reactor_tcp_destroy(FreyaReactor *reactor) {
    while (reactor->tcp_waits != NULL) {
        FreyaTcpWait *wait = reactor->tcp_waits;
        FreyaValue future;
        tcp_wait_unlink(wait);
        /* Detach while the heap is whole: the operation
           voids its future slot, releases its socket borrow
           or closes its connect socket, and drops its state.
           The poll handle is already stopped above, so the
           descriptor close that follows cannot race an
           active poll. */
        if (wait->detach != NULL) {
            /* Remove the track first: the state detaches
               exactly once, here, and the track loop below
               must not detach it again. The VM no longer
               names this reactor at destroy, so the state's
               own untrack cannot find the track. */
            tcp_track_remove(reactor, wait->argument);
            wait->detach(wait->argument);
        }
        future = wait->future;
        wait->future = freya_value_void();
        freya_value_release(future);
        free(wait);
    }
    /* States with no armed wait (a connect still resolving)
       detach here; a state whose wait detached above already
       untracked itself, so each state detaches exactly
       once. Detach untracks, so the head advances. */
    while (reactor->tcp_tracks != NULL) {
        FreyaTcpTrack *track = reactor->tcp_tracks;
        void *argument = track->argument;
        FreyaTcpDetachFn detach = track->detach;
        reactor->tcp_tracks = track->next;
        free(track);
        detach(argument);
    }
    /* Any poll entry still listed closes here; entries
       whose last wait left already closed in rearm. The
       close callback frees each entry and releases its
       reactor reference, on the loop thread or the destroy
       reaper. */
    while (reactor->tcp_polls != NULL) {
        tcp_poll_entry_close(reactor->tcp_polls);
    }
}
