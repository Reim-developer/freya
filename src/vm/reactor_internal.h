#ifndef FREYA_VM_REACTOR_INTERNAL_H
#define FREYA_VM_REACTOR_INTERNAL_H

#include "vm/internal.h"
#include "vm/platform.h"

#include "uv.h"

/* The libuv reactor shared by vm_reactor.c (loop, timers,
   threadpool work, select tracking, destroy),
   vm_reactor_tcp.c (uv_poll readiness for async TCP),
   vm_reactor_curl.c (uv_poll and one uv_timer for the
   libcurl multi handle behind async HTTPS), and
   vm_reactor_process.c (uv_spawn and uv_pipe for async
   child processes).
   These files are the only places that name uv types:
   the reactor is an opaque pointer everywhere else and no
   uv handle reaches the public API. The loop, the timer,
   work, and tcp lists, and the pending-io counter are
   touched only on the VM thread, with the destroy reaper
   exception documented in vm_reactor.c. */

typedef struct TimerGlue TimerGlue;
typedef struct FreyaTcpPoll FreyaTcpPoll;
typedef struct FreyaTcpWait FreyaTcpWait;
typedef struct FreyaTcpTrack FreyaTcpTrack;
typedef struct FreyaCurlPoll FreyaCurlPoll;
typedef struct FreyaHttpsWait FreyaHttpsWait;
typedef struct FreyaHttpMulti FreyaHttpMulti;
typedef struct FreyaProcChild FreyaProcChild;

struct FreyaReactor {
    uv_loop_t loop;
    uv_async_t async;
    FreyaMutex mutex; /* refcount, closing, wake serialization */
    size_t refcount;
    int closing;
    FreyaVm *vm; /* VM thread only; NULL once destroy begins */
    size_t pending_io; /* VM thread only: armed timers, queued
                          work, and tcp waits not yet observed */
    size_t closing_timers; /* VM thread only: finished timer
                              glue whose close callback has not
                              run yet, so a non-blocking loop
                              run still has a callback to
                              deliver */
    TimerGlue *timers;
    FreyaWork *works; /* queued or running, after callback
                         not yet delivered */
    FreyaTcpPoll *tcp_polls; /* one uv_poll per socket */
    FreyaTcpWait *tcp_waits; /* every armed tcp wait */
    FreyaTcpTrack *tcp_tracks; /* every live tcp operation
                                  state, for destroy detach */
    FreyaHttpMulti *http_multi; /* libcurl multi handle,
                                   lazily created */
    uv_timer_t http_timer; /* the one curl timer */
    int http_timer_init;
    int64_t http_curl_deadline_ms; /* libcurl's next timeout,
                                      0 for none */
    FreyaCurlPoll *http_polls; /* live uv_poll per socket lifetime */
    FreyaHttpsWait *https_waits; /* every live https wait */
    size_t https_active; /* live https waits, for the
                            FreyaVmStats maximum */
    FreyaProcChild *proc_children; /* every async child not
                                      yet freed, for destroy */
    void **selects; /* tracked async selects, for destroy */
    size_t select_count;
    size_t select_capacity;
};

/* vm_reactor_tcp.c: cancels every armed tcp wait at VM
   destroy, detaching each wait's state while the heap is
   whole and closing every poll handle. Called by
   freya_vm_reactor_destroy before the handle walk. */
void freya_vm_reactor_tcp_destroy(FreyaReactor *reactor);

/* vm_reactor_curl.c: removes every in-flight https
   transfer at VM destroy, detaching each operation state
   while the heap is whole, and closes the curl timer and
   live poll entries. Called by
   freya_vm_reactor_destroy before the handle walk. */
void freya_vm_reactor_https_destroy(FreyaReactor *reactor);

/* vm_reactor_process.c: kills every async child at VM
   destroy, detaching each pending operation while the heap
   is whole and closing its pipes and operation timers. The
   process handles stay open until their exit callbacks
   reap the children, so the destroy drain or its reaper
   finishes them; returns how many children are not yet
   freed. Called by freya_vm_reactor_destroy before the
   handle walk, which must skip process handles. */
size_t freya_vm_reactor_process_destroy(FreyaReactor *reactor);
size_t freya_vm_reactor_process_remaining(
    FreyaReactor *reactor);
/* Whether a handle is an async child process handle, for
   the destroy walk. */
int freya_vm_reactor_process_is_process_handle(
    uv_handle_t *handle);

/* The poll handle close callback, for the destroy walk:
   a poll handle the tcp destroy already closed is skipped
   by the walk, this covers only a handle it somehow left. */
void freya_vm_reactor_tcp_poll_close(uv_handle_t *handle);

#endif
