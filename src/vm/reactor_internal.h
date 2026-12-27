#ifndef FREYA_VM_REACTOR_INTERNAL_H
#define FREYA_VM_REACTOR_INTERNAL_H

#include "vm/internal.h"
#include "vm/platform.h"

#include "uv.h"

/* The libuv reactor shared by vm_reactor.c (loop, timers,
   threadpool work, select tracking, destroy) and
   vm_reactor_tcp.c (uv_poll readiness for async TCP).
   These two files are the only places that name uv types:
   the reactor is an opaque pointer everywhere else and no
   uv handle reaches the public API. The loop, the timer,
   work, and tcp lists, and the pending-io counter are
   touched only on the VM thread, with the destroy reaper
   exception documented in vm_reactor.c. */

typedef struct TimerGlue TimerGlue;
typedef struct FreyaTcpPoll FreyaTcpPoll;
typedef struct FreyaTcpWait FreyaTcpWait;
typedef struct FreyaTcpTrack FreyaTcpTrack;

struct FreyaReactor {
    uv_loop_t loop;
    uv_async_t async;
    FreyaMutex mutex; /* refcount, closing, wake serialization */
    size_t refcount;
    int closing;
    FreyaVm *vm; /* VM thread only; NULL once destroy begins */
    size_t pending_io; /* VM thread only: armed timers, queued
                          work, and tcp waits not yet observed */
    TimerGlue *timers;
    FreyaWork *works; /* queued or running, after callback
                         not yet delivered */
    FreyaTcpPoll *tcp_polls; /* one uv_poll per socket */
    FreyaTcpWait *tcp_waits; /* every armed tcp wait */
    FreyaTcpTrack *tcp_tracks; /* every live tcp operation
                                  state, for destroy detach */
    void **selects; /* tracked async selects, for destroy */
    size_t select_count;
    size_t select_capacity;
};

/* vm_reactor_tcp.c: cancels every armed tcp wait at VM
   destroy, detaching each wait's state while the heap is
   whole and closing every poll handle. Called by
   freya_vm_reactor_destroy before the handle walk. */
void freya_vm_reactor_tcp_destroy(FreyaReactor *reactor);

/* The poll handle close callback, for the destroy walk:
   a poll handle the tcp destroy already closed is skipped
   by the walk, this covers only a handle it somehow left. */
void freya_vm_reactor_tcp_poll_close(uv_handle_t *handle);

#endif
