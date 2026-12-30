#define _POSIX_C_SOURCE 200809L

#include "vm/reactor_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "uv.h"
#include "vm/platform.h"

/* The libuv reactor behind block_on_task.
 *
 * Ownership is unambiguous: libuv owns the OS readiness
 * machinery (epoll, kqueue, IOCP), one-shot timers, the
 * cross-thread async wakeup, uv_poll readiness for async
 * TCP (vm_reactor_tcp.c), uv_poll readiness for the
 * libcurl multi handle behind async HTTPS
 * (vm_reactor_curl.c), uv_spawn and uv_pipe for async
 * child processes (vm_reactor_process.c), and the
 * threadpool that runs blocking file and DNS resolution
 * work through uv_queue_work; the VM scheduler in
 * vm_async.c owns tasks, futures, channels,
 * select, cooperative cancellation, deadlock detection, and
 * error capture. No uv handle ever reaches the public API:
 * this file, vm_reactor_tcp.c, vm_reactor_curl.c, and
 * vm_reactor_process.c are the only places that name uv
 * types, and the reactor is an opaque pointer in the VM.
 *
 * One loop per VM, created lazily at the first block_on_task,
 * never the default loop: thread VMs each run their own
 * heap and their own loop, so no loop is shared across
 * threads. block_on_task drives the loop, never the reverse: it
 * runs UV_RUN_NOWAIT while scheduler work is runnable and
 * UV_RUN_ONCE to park when nothing is, and never
 * UV_RUN_DEFAULT, which would swallow pending spawned tasks
 * that outermost block_on_task exit must drop. Callbacks never
 * run Freya code: the async callback is a pure wakeup and
 * the timer callback only enqueues its future for the
 * scheduler to poll, so error capture and deferred cleanup
 * keep running exactly where they ran before.
 *
 * Cross-thread lifetime: channel interest registrations
 * hold a counted reference to the reactor, so a sender on
 * another thread can always wake it safely. Waking a
 * reactor that is closing is a no-op serialized by the
 * reactor mutex against the close, so uv_async_send never
 * touches a closing handle. The loop, the timer list, the
 * work list, and the pending-io counter are touched only
 * on the VM thread, with one exception at destroy below.
 *
 * GC roots: each armed timer glue, each queued work glue,
 * each armed tcp wait, each in-flight https transfer, and
 * each pending async process operation retains the future
 * it will enqueue, so pending work keeps its future (and
 * the suspended task waiting on it) alive even when user
 * code
 * drops every reference. The timer reference is released
 * exactly once in the timer handle's close callback on the
 * loop thread, the work reference exactly once in the
 * after-work callback on the loop thread, and the tcp wait
 * reference exactly once when the wait finishes, is
 * cancelled, or is detached at VM destroy, always on the
 * loop thread; finishing a glue (fire, cancel, or VM
 * destroy) is idempotent, so no path releases twice. The
 * https wait reference is released exactly once when its
 * result is taken, it is cancelled, or it is detached at
 * VM destroy, always on the loop thread, and so is the
 * process operation reference.
 *
 * The threadpool is process-global: every VM loop queues
 * onto the same libuv pool, sized by libuv's
 * UV_THREADPOOL_SIZE environment variable (default 4),
 * which libuv reads once when the pool first initializes.
 * Freya validates the variable before the first queue so
 * an invalid value is an explicit operation failure, never
 * libuv's silent atoi outcome (0 or non-numeric text
 * becomes 1, a negative value wraps to the 1024 maximum,
 * an over-maximum value clamps to 1024). A value changed
 * after the pool initializes has no effect, and a pool an
 * embedder initialized before Freya's first queue keeps
 * its size; both are the documented process-global scope.
 *
 * VM destroy with work still queued or running cancels
 * what has not started (its after callback is delivered
 * by the destroy drain), detaches the glue futures on the
 * VM thread while the heap is whole, and never waits for
 * running work: a detached reaper thread adopts the loop,
 * runs it until the running work's after callbacks land,
 * and closes it. Those after callbacks touch no future
 * and no VM state, only the work argument's release, so
 * destroying a VM cannot free memory under a pool thread
 * and cannot hang program exit on a slow transfer. An
 * in-flight https transfer needs no reaper: destroy
 * removes its handle from the multi handle on the VM
 * thread, libcurl closes its sockets, and the state
 * detaches while the heap is whole. A running async child
 * is killed and detached the same way, but its process
 * handle stays open until the exit callback reaps it, in
 * the destroy drain or on the reaper, so destroy never
 * hangs on it and never strands a zombie.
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

/* One queued file or DNS operation. The glue is reference
   counted between the future slot and the after callback,
   so cancelling or observing the future can drop the slot
   reference while the request is still queued or running,
   and the request memory stays valid until the after
   callback returns, as libuv requires. */
struct FreyaWork {
    uv_work_t request;
    FreyaReactor *reactor; /* held reference */
    FreyaVm *vm; /* loop thread only; NULL once detached */
    FreyaValue future; /* owned; released in the after
                          callback, or by destroy detach */
    FreyaWorkFn work;
    FreyaWorkFn release_arg;
    void *argument;
    FreyaMutex mutex; /* refcount, detached vs slot release */
    size_t refcount;
    int detached; /* destroy took the future; after callback
                     releases only the argument */
    int accounted; /* pending-io already settled */
    struct FreyaWork *next;
};


/* The longest single uv_timer arm. A deadline further out
   re-arms on fire instead of handing libuv a timeout whose
   internal deadline arithmetic could wrap and fire at
   once: async::sleep(INT64_MAX) must wait, not complete. */
#define FREYA_TIMER_ARM_CAP_MS INT64_C(31536000000)

static void reactor_async_callback(uv_async_t *async) {
    /* Pure wakeup: returning from uv_run is the signal, and
       block_on_task rechecks its own readiness. No Freya code,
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
        if (vm->stats != NULL) {
            vm->stats->reactor_nowait_runs++;
        }
        uv_run(&vm->reactor->loop, UV_RUN_NOWAIT);
    }
}

int freya_vm_reactor_needs_nowait(FreyaVm *vm) {
    return vm->reactor != NULL &&
           (vm->reactor->pending_io > 0 ||
            vm->reactor->closing_timers > 0);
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

/* UV_THREADPOOL_SIZE is libuv's variable and the pool is
   libuv's, but its parsing is atoi into an unsigned count:
   unset is the default 4, 0 and non-numeric text become 1,
   a negative value wraps past the maximum and clamps to
   1024, trailing junk is ignored, and an over-maximum
   value clamps to 1024 (src/threadpool.c in the pinned
   libuv 1.48.0). None of that is explicit, so Freya accepts
   only unset or decimal digits forming 1 to 1024 and fails
   the operation otherwise, before the pool can initialize
   on a value the operator did not write. */
int freya_vm_threadpool_size_valid(const char *value) {
    long size = 0;
    const char *at;
    if (value == NULL) {
        return 1;
    }
    if (*value == '\0') {
        return 0;
    }
    for (at = value; *at != '\0'; at++) {
        if (*at < '0' || *at > '9') {
            return 0;
        }
        size = size * 10 + (*at - '0');
        if (size > 1024) {
            return 0;
        }
    }
    return size >= 1;
}

/* Pool initialization gate: the first successful queue
   initializes the process-global pool and fixes its size,
   so validation and that queue are serialized across VM
   threads. An invalid value leaves the pool uninitialized,
   so correcting the variable lets a later operation
   initialize it; once initialized, the variable is never
   read again. The lock is held only around the check and
   the non-blocking enqueue, and neither callback queues
   work, so it cannot deadlock. */
static uv_once_t pool_gate_once = UV_ONCE_INIT;
static uv_mutex_t pool_gate_lock;
static int pool_initialized;

static void pool_gate_init(void) {
    uv_mutex_init(&pool_gate_lock);
}

static void work_glue_release(FreyaWork *glue) {
    int last;
    freya_mutex_lock(&glue->mutex);
    last = --glue->refcount == 0;
    freya_mutex_unlock(&glue->mutex);
    if (!last) {
        return;
    }
    freya_vm_reactor_release(glue->reactor);
    freya_mutex_destroy(&glue->mutex);
    free(glue);
}

static void work_run(uv_work_t *request) {
    FreyaWork *glue = (FreyaWork *)request->data;
    /* Pool thread: the argument only, never Freya values,
       never the VM. Queued work cancelled before it starts
       never reaches here; libuv substitutes its own
       cancelled stub. */
    glue->work(glue->argument);
}

static void work_after(uv_work_t *request, int status) {
    FreyaWork *glue = (FreyaWork *)request->data;
    FreyaReactor *reactor = glue->reactor;
    FreyaWork **link;
    int detached;
    /* Loop thread, or the destroy reaper thread when
       detached. Unlink first so destroy and the reaper see
       the remaining work accurately. */
    for (link = &reactor->works; *link != NULL;
         link = &(*link)->next) {
        if (*link == glue) {
            *link = glue->next;
            break;
        }
    }
    glue->next = NULL;
    freya_mutex_lock(&glue->mutex);
    detached = glue->detached;
    freya_mutex_unlock(&glue->mutex);
    if (!detached) {
        FreyaValue future = glue->future;
        glue->future = freya_value_void();
        if (!glue->accounted) {
            glue->accounted = 1;
            if (reactor->pending_io > 0) {
                reactor->pending_io--;
            }
        }
        if (status != UV_ECANCELED) {
            /* Enqueue only: the scheduler polls the future
               next turn and completes it there, so no Freya
               code and no completion logic runs inside a
               libuv callback. A cancelled future is already
               failed by the cancelling poll and is not
               enqueued again. */
            freya_vm_future_enqueue(glue->vm, future);
        }
        freya_value_release(future);
    }
    /* Exactly once on every ending: completed, cancelled
       while queued, discarded while running, or detached
       at destroy. */
    glue->release_arg(glue->argument);
    work_glue_release(glue); /* the after-callback reference */
}

int freya_vm_reactor_queue_work(FreyaVm *vm, FreyaValue future,
                                FreyaWorkFn work,
                                FreyaWorkFn release_arg,
                                void *argument,
                                FreyaWork **work_out,
                                const char **error_out) {
    FreyaReactor *reactor = freya_vm_reactor_ensure(vm);
    FreyaWork *glue;
    int queued;
    if (reactor == NULL) {
        *error_out = "could not create the asynchronous reactor";
        return 0;
    }
    glue = (FreyaWork *)freya_xrealloc(NULL, sizeof *glue);
    memset(glue, 0, sizeof *glue);
    freya_mutex_init(&glue->mutex);
    glue->reactor = reactor;
    freya_vm_reactor_retain(reactor);
    glue->vm = vm;
    glue->future = freya_value_retain(future);
    glue->work = work;
    glue->release_arg = release_arg;
    glue->argument = argument;
    glue->refcount = 2; /* the future slot and the after
                           callback */
    glue->request.data = glue;
    uv_once(&pool_gate_once, pool_gate_init);
    uv_mutex_lock(&pool_gate_lock);
    if (!pool_initialized &&
        !freya_vm_threadpool_size_valid(
            getenv("UV_THREADPOOL_SIZE"))) {
        uv_mutex_unlock(&pool_gate_lock);
        freya_value_release(glue->future);
        freya_vm_reactor_release(reactor);
        freya_mutex_destroy(&glue->mutex);
        free(glue);
        *error_out = "UV_THREADPOOL_SIZE must be a decimal "
                     "integer from 1 to 1024";
        return 0;
    }
    /* Link and account before queueing so a completion can
       never be observed unlisted, and queue under the gate
       so the first queue's pool initialization cannot race
       another VM thread's validation. */
    glue->next = reactor->works;
    reactor->works = glue;
    reactor->pending_io++;
    queued = uv_queue_work(&reactor->loop, &glue->request,
                           work_run, work_after) == 0;
    if (queued) {
        pool_initialized = 1;
        if (vm->stats != NULL) {
            vm->stats->threadpool_work_queued++;
        }
    }
    uv_mutex_unlock(&pool_gate_lock);
    if (!queued) {
        FreyaWork **link;
        for (link = &reactor->works; *link != NULL;
             link = &(*link)->next) {
            if (*link == glue) {
                *link = glue->next;
                break;
            }
        }
        if (reactor->pending_io > 0) {
            reactor->pending_io--;
        }
        freya_value_release(glue->future);
        freya_vm_reactor_release(reactor);
        freya_mutex_destroy(&glue->mutex);
        free(glue);
        *error_out = "could not queue work on the threadpool";
        return 0;
    }
    *work_out = glue;
    return 1;
}

void *freya_vm_reactor_work_argument(FreyaWork *work) {
    return work->argument;
}

void freya_vm_reactor_work_cancel(FreyaWork *work) {
    /* Loop thread only, like every uv request operation.
       Queued work is removed and its after callback reports
       UV_ECANCELED; running work reports failure here and
       finishes, with the caller discarding its result.
       Either way the pending-io accounting settles now: the
       cancelled wait is no longer a readiness source, so it
       must not mask deadlock detection while running work
       drains. The after callback sees accounted set and
       does not settle it twice. */
    (void)uv_cancel((uv_req_t *)&work->request);
    if (!work->accounted) {
        work->accounted = 1;
        if (work->reactor->pending_io > 0) {
            work->reactor->pending_io--;
        }
    }
}

void freya_vm_reactor_work_release(FreyaWork *work) {
    work_glue_release(work); /* the future slot reference */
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
    reactor->closing_timers++;
    uv_timer_stop(&glue->timer);
    uv_close((uv_handle_t *)&glue->timer, timer_glue_close);
}

static void timer_glue_close(uv_handle_t *handle) {
    TimerGlue *glue = (TimerGlue *)handle->data;
    FreyaValue future = glue->future;
    if (glue->reactor->closing_timers > 0) {
        glue->reactor->closing_timers--;
    }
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
        reactor->closing_timers++;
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
    if (freya_vm_reactor_process_is_process_handle(handle)) {
        /* Only the exit callback closes a process handle:
           closing it here would strand the killed child as
           a zombie nobody reaps. The drain or the reaper
           runs the loop until the exit callback lands. */
        return;
    }
    if (!uv_is_closing(handle)) {
        /* Timer handles carry their glue in data and release
           it in timer_glue_close; the async handle has no
           data and needs no callback. Finishing every timer
           glue before the walk means this only ever closes
           the async handle, but the walk is the guarantee
           that no handle outlives the loop. */
        uv_close(handle,
                 uv_handle_get_type(handle) == UV_TIMER
                     ? timer_glue_close
                 : uv_handle_get_type(handle) == UV_POLL
                     ? freya_vm_reactor_tcp_poll_close
                     : NULL);
    }
}

static void reactor_loop_close_or_abort(FreyaReactor *reactor) {
    int error = uv_loop_close(&reactor->loop);
    if (error != 0) {
        /* A UV_EBUSY here is a glue bug (a handle or request
           was left alive), never a condition to swallow. */
        fprintf(stderr,
                "freya: internal error: uv_loop_close failed: %s\n",
                uv_strerror(error));
        abort();
    }
}

/* Destroy reaper: adopts a loop whose running work has not
   finished or whose killed async children have not exited
   yet, runs it until every after and exit callback lands
   (the other handles are already closing, so the pending
   requests and process handles are the only things keeping
   the loop alive), closes the loop, and releases the VM's
   reactor reference. Detached callbacks release only their
   work argument or child glue, so nothing here touches the
   destroyed VM or its heap. */
static void *reactor_reaper_main(void *argument) {
    FreyaReactor *reactor = (FreyaReactor *)argument;
    uv_run(&reactor->loop, UV_RUN_DEFAULT);
    reactor_loop_close_or_abort(reactor);
    freya_vm_reactor_release(reactor);
    return NULL;
}

/* VM destroy: close every handle, run the closing
   callbacks, and close the loop. Queued work is cancelled
   and its after callback drains here; running work is
   detached and adopted by a reaper thread, so destroy
   never waits for a transfer and never frees memory under
   a pool thread. Safe to call when no reactor was created,
   and safe to call again after finalizers created a fresh
   one. */
void freya_vm_reactor_destroy(FreyaVm *vm) {
    FreyaReactor *reactor = vm->reactor;
    FreyaWork *glue;
    FreyaThread reaper;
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
    /* Armed tcp waits next: each detach releases its socket
       borrow (or closes its in-progress connect socket) and
       its future reference while the heap is whole, and
       every poll handle closes before the walk below. */
    freya_vm_reactor_tcp_destroy(reactor);
    /* In-flight https transfers next: each handle leaves
       the multi handle and its state detaches while the
       heap is whole, and the curl timer and cached poll
       entries close before the walk below, so the walk
       never mistakes them for timer or tcp glue. */
    freya_vm_reactor_https_destroy(reactor);
    /* Async children next: each pending operation detaches
       while the heap is whole, the child is killed, and
       its pipes and operation timers close before the walk
       below. The process handles stay open for their exit
       callbacks, which the drain or the reaper delivers. */
    freya_vm_reactor_process_destroy(reactor);
    /* Cancel and detach every queued or running operation:
       queued work never runs, running work finishes into
       the discard, and each glue future reference is
       released here exactly once, on the VM thread while
       the heap is whole, so the after callback (here in
       the drain, or on the reaper) releases only the work
       argument. Work whose future was abandoned without
       cancellation or observation still carries its slot
       references in the future aux slot; detach releases
       those too and voids the slot, so an abandoned
       operation cannot leak its glue or state past the VM
       that queued it. A slot already voided by cancellation
       released its references there and is left alone. */
    for (glue = reactor->works; glue != NULL;) {
        FreyaWork *next = glue->next;
        FreyaValue future;
        int abandoned;
        (void)uv_cancel((uv_req_t *)&glue->request);
        freya_mutex_lock(&glue->mutex);
        glue->detached = 1;
        glue->accounted = 1;
        glue->vm = NULL;
        future = glue->future;
        glue->future = freya_value_void();
        freya_mutex_unlock(&glue->mutex);
        abandoned =
            future.array->items[FREYA_FUT_SLOT_AUX].kind ==
                FREYA_TYPE_PTR &&
            freya_value_as_ptr(
                future.array->items[FREYA_FUT_SLOT_AUX]) == glue;
        if (abandoned) {
            future.array->items[FREYA_FUT_SLOT_AUX] =
                freya_value_void();
            glue->release_arg(glue->argument);
        }
        freya_value_release(future);
        if (abandoned) {
            work_glue_release(glue); /* the slot reference */
        }
        glue = next;
    }
    uv_walk(&reactor->loop, reactor_close_handle, NULL);
    /* Drain closing callbacks and cancelled-work after
       callbacks without parking: each NOWAIT pass delivers
       what is ready, and the loop stops being alive or the
       remaining work and children stop shrinking when only
       running work or a killed child awaiting its exit
       callback remains. */
    while (uv_loop_alive(&reactor->loop)) {
        FreyaWork *before = reactor->works;
        size_t children_before =
            freya_vm_reactor_process_remaining(reactor);
        uv_run(&reactor->loop, UV_RUN_NOWAIT);
        if (reactor->works == before &&
            freya_vm_reactor_process_remaining(reactor) ==
                children_before &&
            (reactor->works != NULL || children_before > 0)) {
            break; /* only running work or children remain */
        }
    }
    if (reactor->works == NULL &&
        freya_vm_reactor_process_remaining(reactor) == 0) {
        reactor_loop_close_or_abort(reactor);
        freya_vm_reactor_release(reactor);
        return;
    }
    if (freya_thread_start(&reaper, reactor_reaper_main,
                           reactor)) {
        /* Detached in effect: the reaper owns the VM's
           reactor reference and closes the loop when the
           running work lands. */
#if !defined(_WIN32)
        pthread_detach(reaper);
#else
        CloseHandle(reaper);
#endif
        return;
    }
    /* No reaper thread could start: park here until the
       running work lands rather than closing a loop with
       live requests. Correct, merely blocking, and reached
       only when thread creation itself fails. */
    uv_run(&reactor->loop, UV_RUN_DEFAULT);
    reactor_loop_close_or_abort(reactor);
    freya_vm_reactor_release(reactor);
}
