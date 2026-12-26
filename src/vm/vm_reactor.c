#define _POSIX_C_SOURCE 200809L

#include "vm/internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "uv.h"
#include "vm/platform.h"

/* The libuv reactor behind block_on.
 *
 * Ownership is unambiguous: libuv owns the OS readiness
 * machinery (epoll, kqueue, IOCP), one-shot timers, and the
 * cross-thread async wakeup; the VM scheduler in vm_async.c
 * owns tasks, futures, channels, select, cooperative
 * cancellation, deadlock detection, and error capture. No
 * uv handle ever reaches the public API: this file is the
 * only place that names uv types, and the reactor is an
 * opaque pointer in the VM.
 *
 * One loop per VM, created lazily at the first block_on,
 * never the default loop: thread VMs each run their own
 * heap and their own loop, so no loop is shared across
 * threads. block_on drives the loop, never the reverse: it
 * runs UV_RUN_NOWAIT while scheduler work is runnable and
 * UV_RUN_ONCE to park when nothing is, and never
 * UV_RUN_DEFAULT, which would swallow pending spawned tasks
 * that outermost block_on exit must drop. Callbacks never
 * run Freya code: the async callback is a pure wakeup and
 * the timer callback only enqueues its future for the
 * scheduler to poll, so error capture and deferred cleanup
 * keep running exactly where they ran before.
 *
 * Cross-thread lifetime: channel interest registrations and
 * file/HTTP worker states hold a counted reference to the
 * reactor, so a sender or worker on another thread can
 * always wake it safely. Waking a reactor that is closing
 * is a no-op serialized by the reactor mutex against the
 * close, so uv_async_send never touches a closing handle.
 * The loop, the timer list, and the pending-io counter are
 * touched only on the VM thread.
 *
 * GC roots: each armed timer glue retains the future it
 * will enqueue, so a pending timer keeps its future (and
 * the suspended task waiting on it) alive even when user
 * code drops every reference. The reference is released
 * exactly once, in the timer handle's close callback on
 * the loop thread; finishing a glue (fire, cancel, or VM
 * destroy) is idempotent, so no path releases twice.
 */

typedef struct TimerGlue TimerGlue;
struct TimerGlue {
    uv_timer_t timer;
    FreyaReactor *reactor;
    FreyaVm *vm;
    FreyaValue future; /* owned; released in the close callback */
    int64_t deadline_ms;
    int finished; /* stop and close already issued */
    TimerGlue *next;
};

struct FreyaReactor {
    uv_loop_t loop;
    uv_async_t async;
    FreyaMutex mutex; /* refcount, closing, wake serialization */
    size_t refcount;
    int closing;
    FreyaVm *vm; /* VM thread only; NULL once destroy begins */
    size_t pending_io; /* VM thread only: armed timers and
                          file/HTTP workers not yet observed */
    TimerGlue *timers;
    void **selects; /* tracked async selects, for destroy */
    size_t select_count;
    size_t select_capacity;
};

/* The longest single uv_timer arm. A deadline further out
   re-arms on fire instead of handing libuv a timeout whose
   internal deadline arithmetic could wrap and fire at
   once: async::sleep(INT64_MAX) must wait, not complete. */
#define FREYA_TIMER_ARM_CAP_MS INT64_C(31536000000)

static void reactor_async_callback(uv_async_t *async) {
    /* Pure wakeup: returning from uv_run is the signal, and
       block_on rechecks its own readiness. No Freya code,
       no VM dereference, so a wake racing destroy is safe. */
    (void)async;
}

FreyaReactor *freya_vm_reactor_ensure(FreyaVm *vm) {
    FreyaReactor *reactor;
    if (vm->reactor != NULL) {
        return vm->reactor;
    }
    reactor = (FreyaReactor *)freya_xrealloc(NULL, sizeof *reactor);
    memset(reactor, 0, sizeof *reactor);
    freya_mutex_init(&reactor->mutex);
    reactor->refcount = 1; /* the VM's own reference */
    reactor->vm = vm;
    if (uv_loop_init(&reactor->loop) != 0 ||
        uv_async_init(&reactor->loop, &reactor->async,
                      reactor_async_callback) != 0) {
        freya_mutex_destroy(&reactor->mutex);
        free(reactor);
        return NULL;
    }
    vm->reactor = reactor;
    return reactor;
}

void freya_vm_reactor_retain(FreyaReactor *reactor) {
    if (reactor == NULL) {
        return;
    }
    freya_mutex_lock(&reactor->mutex);
    reactor->refcount++;
    freya_mutex_unlock(&reactor->mutex);
}

void freya_vm_reactor_release(FreyaReactor *reactor) {
    int last;
    if (reactor == NULL) {
        return;
    }
    freya_mutex_lock(&reactor->mutex);
    last = --reactor->refcount == 0;
    freya_mutex_unlock(&reactor->mutex);
    if (!last) {
        return;
    }
    /* The VM reference is released only after the loop is
       closed, and every other holder releases after its
       last wake attempt, so reaching zero means the loop
       is closed and nobody can wake it again. */
    free(reactor->selects);
    freya_mutex_destroy(&reactor->mutex);
    free(reactor);
}

void freya_vm_reactor_wake(FreyaReactor *reactor) {
    if (reactor == NULL) {
        return;
    }
    /* Serialized against destroy setting closing: the send
       either lands while the async handle is open (and its
       callback runs before or during destroy) or is skipped
       once closing begins. uv_async_send is the one
       thread-safe libuv call, and it coalesces, so a burst
       of channel signals costs one wakeup. */
    freya_mutex_lock(&reactor->mutex);
    if (!reactor->closing) {
        uv_async_send(&reactor->async);
    }
    freya_mutex_unlock(&reactor->mutex);
}

void freya_vm_reactor_run_nowait(FreyaVm *vm) {
    if (vm->reactor != NULL) {
        uv_run(&vm->reactor->loop, UV_RUN_NOWAIT);
    }
}

void freya_vm_reactor_run_once(FreyaVm *vm) {
    if (vm->reactor != NULL) {
        uv_run(&vm->reactor->loop, UV_RUN_ONCE);
    }
}

size_t freya_vm_reactor_pending_io(FreyaVm *vm) {
    return vm->reactor == NULL ? 0 : vm->reactor->pending_io;
}

void freya_vm_reactor_pending_io_add(FreyaVm *vm, int delta) {
    if (vm->reactor == NULL) {
        return;
    }
    if (delta > 0) {
        vm->reactor->pending_io += (size_t)delta;
    } else if (vm->reactor->pending_io >= (size_t)-delta) {
        vm->reactor->pending_io -= (size_t)-delta;
    } else {
        vm->reactor->pending_io = 0;
    }
}

static uint64_t timer_arm_timeout(int64_t deadline_ms) {
    int64_t remaining = deadline_ms - freya_now_ms();
    if (remaining < 0) {
        remaining = 0;
    }
    if (remaining > FREYA_TIMER_ARM_CAP_MS) {
        remaining = FREYA_TIMER_ARM_CAP_MS;
    }
    return (uint64_t)remaining;
}

static void timer_glue_close(uv_handle_t *handle);

/* Issues stop and close exactly once and unlinks the glue.
   The owned future reference is released in the close
   callback, never here, so every ending (fire, cancel, VM
   destroy) releases it in exactly one place on the loop
   thread. */
static void timer_glue_finish(TimerGlue *glue) {
    FreyaReactor *reactor = glue->reactor;
    TimerGlue **link;
    if (glue->finished) {
        return;
    }
    glue->finished = 1;
    for (link = &reactor->timers; *link != NULL;
         link = &(*link)->next) {
        if (*link == glue) {
            *link = glue->next;
            break;
        }
    }
    glue->next = NULL;
    if (reactor->pending_io > 0) {
        reactor->pending_io--;
    }
    uv_timer_stop(&glue->timer);
    uv_close((uv_handle_t *)&glue->timer, timer_glue_close);
}

static void timer_glue_close(uv_handle_t *handle) {
    TimerGlue *glue = (TimerGlue *)handle->data;
    FreyaValue future = glue->future;
    glue->future = freya_value_void();
    freya_value_release(future);
    free(glue);
}

static void timer_glue_fire(uv_timer_t *timer) {
    TimerGlue *glue = (TimerGlue *)timer->data;
    if (glue->finished) {
        return;
    }
    if (freya_now_ms() < glue->deadline_ms) {
        /* Armed at the cap, or fired a millisecond early:
           re-arm for the remainder instead of completing a
           sleep or a select after arm before its deadline. */
        uv_timer_start(timer, timer_glue_fire,
                       timer_arm_timeout(glue->deadline_ms), 0);
        return;
    }
    /* Enqueue only: the scheduler polls the future next
       turn and completes it there, so no Freya code and no
       completion logic runs inside a libuv callback. */
    freya_vm_future_enqueue(glue->vm, glue->future);
    timer_glue_finish(glue);
}

int freya_vm_reactor_timer_start(FreyaVm *vm, FreyaValue future,
                                 int64_t deadline_ms) {
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    TimerGlue *glue;
    if (reactor == NULL) {
        return 0;
    }
    for (glue = reactor->timers; glue != NULL; glue = glue->next) {
        if (glue->future.array == future.array) {
            return 1; /* already armed for this future */
        }
    }
    glue = (TimerGlue *)freya_xrealloc(NULL, sizeof *glue);
    memset(glue, 0, sizeof *glue);
    glue->reactor = reactor;
    glue->vm = vm;
    glue->future = freya_value_retain(future);
    glue->deadline_ms = deadline_ms;
    if (uv_timer_init(&reactor->loop, &glue->timer) != 0) {
        freya_value_release(glue->future);
        free(glue);
        return 0;
    }
    glue->timer.data = glue;
    if (uv_timer_start(&glue->timer, timer_glue_fire,
                       timer_arm_timeout(deadline_ms), 0) != 0) {
        uv_close((uv_handle_t *)&glue->timer, timer_glue_close);
        return 0;
    }
    glue->next = reactor->timers;
    reactor->timers = glue;
    reactor->pending_io++;
    return 1;
}

void freya_vm_reactor_timer_cancel(FreyaVm *vm, FreyaValue future) {
    FreyaReactor *reactor = vm->reactor;
    TimerGlue *glue;
    if (reactor == NULL) {
        return;
    }
    for (glue = reactor->timers; glue != NULL; glue = glue->next) {
        if (glue->future.array == future.array) {
            timer_glue_finish(glue);
            return;
        }
    }
}

void freya_vm_reactor_select_track(FreyaVm *vm, void *select) {
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    size_t i;
    if (reactor == NULL) {
        return;
    }
    for (i = 0; i < reactor->select_count; i++) {
        if (reactor->selects[i] == select) {
            return;
        }
    }
    if (reactor->select_count == reactor->select_capacity) {
        reactor->select_capacity =
            reactor->select_capacity == 0
                ? 4
                : reactor->select_capacity * 2;
        reactor->selects = (void **)freya_xrealloc(
            reactor->selects,
            reactor->select_capacity * sizeof *reactor->selects);
    }
    reactor->selects[reactor->select_count++] = select;
}

void freya_vm_reactor_select_untrack(FreyaVm *vm, void *select) {
    FreyaReactor *reactor = vm->reactor;
    size_t i;
    if (reactor == NULL) {
        return;
    }
    for (i = 0; i < reactor->select_count; i++) {
        if (reactor->selects[i] == select) {
            reactor->selects[i] =
                reactor->selects[--reactor->select_count];
            return;
        }
    }
}

static void reactor_close_handle(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) {
        /* Timer handles carry their glue in data and release
           it in timer_glue_close; the async handle has no
           data and needs no callback. Finishing every timer
           glue before the walk means this only ever closes
           the async handle, but the walk is the guarantee
           that no handle outlives the loop. */
        uv_close(handle,
                 handle->data != NULL ? timer_glue_close : NULL);
    }
}

/* VM destroy: close every handle, run the closing
   callbacks, and close the loop. A UV_EBUSY from
   uv_loop_close is a glue bug (a handle or request was
   left alive), never a condition to swallow. Safe to call
   when no reactor was created, and safe to call again
   after finalizers created a fresh one. */
void freya_vm_reactor_destroy(FreyaVm *vm) {
    FreyaReactor *reactor = vm->reactor;
    int error;
    if (reactor == NULL) {
        return;
    }
    vm->reactor = NULL;
    freya_mutex_lock(&reactor->mutex);
    reactor->closing = 1;
    freya_mutex_unlock(&reactor->mutex);
    reactor->vm = NULL;
    /* Tracked async selects first: destroying one removes
       its channel interest, cancels its pending send, and
       releases its channel handles while the heap is whole.
       Their deadline timers are finished by the walk below
       through the timer list. */
    while (reactor->select_count > 0) {
        void *select = reactor->selects[--reactor->select_count];
        freya_vm_select_destroy(select);
    }
    while (reactor->timers != NULL) {
        timer_glue_finish(reactor->timers);
    }
    uv_walk(&reactor->loop, reactor_close_handle, NULL);
    while (uv_loop_alive(&reactor->loop)) {
        /* Every handle is closing and there are no libuv
           requests (file and HTTP workers are plain threads
           that only wake the reactor), so each iteration
           runs closing callbacks and the loop drains. */
        uv_run(&reactor->loop, UV_RUN_NOWAIT);
    }
    error = uv_loop_close(&reactor->loop);
    if (error != 0) {
        fprintf(stderr,
                "freya: internal error: uv_loop_close failed: %s\n",
                uv_strerror(error));
        abort();
    }
    freya_vm_reactor_release(reactor);
}
