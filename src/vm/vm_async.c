#define _POSIX_C_SOURCE 200809L

#include "vm/internal.h"

#include "freya/gc.h"

#include <stdlib.h>
#include <string.h>

#include "core/alloc.h"
#include "freya/gc.h"
#include "vm/net.h"
#include "vm/platform.h"

/* Generated code carries no UBSan function-type metadata; see
   the same opt-out in vm.c and vm_generator.c. Polling a future
   whose body compiled to native code calls the generated entry
   directly, so poll_frame opts out of that one check. */
#if defined(__clang__)
#define FREYA_CALLS_GENERATED_CODE \
    __attribute__((no_sanitize("function")))
#else
#define FREYA_CALLS_GENERATED_CODE
#endif

/* Async/await on the refcounted heap.
 *
 * An async function call packages arguments and captures into a
 * Future heap value without running the body, exactly like a
 * generator call packages an Iterator. Polling a future swaps
 * its suspended stack into the VM and runs until the next await,
 * return, or failure. Await is an expression: the operand future
 * is popped, the frame suspends with its operand stack intact,
 * and resuming pushes the awaited result where the operand was.
 * Because the suspended stack lives inside the heap graph,
 * cycles through async locals are collected like generator
 * cycles, and dropping a pending future releases its locals.
 *
 * Scheduling is explicit. Calling an async function only creates
 * a future; spawn enqueues a task, awaiting a future
 * enqueues it, and block_on_task drives the event loop until its
 * future completes. There is no hidden executor: a spawned task
 * that nobody drives does not run, and pending tasks left when
 * main returns are dropped. The loop is cooperative and
 * single-threaded per VM; timers, channel readiness, TCP
 * socket readiness, HTTPS transfers on the libcurl multi
 * handle, and file and DNS work queued on the libuv
 * threadpool are the readiness sources. The readiness machinery is libuv
 * (vm_reactor.c): one loop per VM, driven by block_on_task with
 * UV_RUN_NOWAIT while work is runnable and UV_RUN_ONCE to
 * park, never UV_RUN_DEFAULT. Timers are one-shot uv_timer
 * handles, cross-thread channel readiness wakes only the
 * VMs registered on that channel through uv_async, blocking
 * file operations queue through uv_queue_work on the
 * process-global pool (UV_THREADPOOL_SIZE, default 4),
 * HTTPS transfers drive libcurl's multi handle through
 * uv_poll socket readiness and one uv_timer, and
 * callbacks only enqueue futures, so every semantic
 * above runs exactly where it ran before.
 *
 * Errors are captured into the future, not raised into the
 * loop: a failing task stores its message, and the error
 * re-raises at the await, block_on_task, or join point that observes
 * it. Cancellation is cooperative: cancel() on a waiting task
 * resumes it with a cancellation error at its await point;
 * cancel() on an unstarted task fails it immediately. A task
 * that never awaits again cannot be cancelled mid-computation.
 *
 * Future layout (heap array):
 *   [0] state: 0 pending, 1 running, 2 waiting, 3 ready,
 *       4 failed, 5 cancelled
 *   [1] suspended stack array, or void
 *   [2] suspended stack count
 *   [3] compiled function index, or -1 for a primitive
 *   [4] resume instruction pointer
 *   [5] result value, or error string when failed/cancelled
 *   [6] future being awaited, or void
 *   [7] primitive kind: 0 frame, 1 timer, 2 yield, 3 channel
 *       recv, 4 file read, 5 channel send, 6 file write,
 *       7 https get, 8 select, 9..14 async TCP (connect,
 *       read, write, read_bytes, write_bytes, accept)
 *   [8] primitive aux: deadline, channel, path, or [url, ca]
 *   [9] enum index for primitive results
 *   [10] cancel requested flag
 *   [11] waiters array, or void
 *   [12] queued flag
 *   [13] started flag (frame futures)
 *   [14] deferred cleanup records array, or void
 *   [15] compiled program pointer, for finalizer routing
 *   [16] state tag (see freya/gc.h)
 *   [17] task ownership: 0 owned, 1 detached, 2 group-owned,
 *       3 outcome observed (await, block_on_task, or join)
 *   [18] completion sequence, stamped when the future
 *       settles; a group join reports the first failure by
 *       this order
 *
 * Ownership is explicit. A spawned task is owned until it is
 * awaited, detached with detach_task, or spawned into a
 * TaskGroup whose join observes it. A pending owned or
 * group-owned task at the outermost block_on_task return is
 * a runtime error: it is cancelled, its deferred cleanup
 * runs, and a cleanup failure chains into the error. Only a
 * detached task drops silently there, because detach_task
 * or detach_group was written. A failed owned task nobody
 * observed is likewise an error at that boundary; a
 * detached failure is suppressed, and a group failure is
 * the join's to report.
 */

enum {
    FUT_STATE = 0,
    FUT_STACK = 1,
    FUT_STACK_COUNT = 2,
    FUT_FUNCTION = 3,
    FUT_IP = 4,
    FUT_RESULT = 5,
    FUT_WAITING_ON = 6,
    FUT_PRIMITIVE = 7,
    FUT_AUX = FREYA_FUT_SLOT_AUX,
    FUT_ENUM_INDEX = 9,
    FUT_CANCEL = 10,
    FUT_WAITERS = 11,
    FUT_QUEUED = 12,
    FUT_STARTED = 13,
    FUT_DEFERS = FREYA_FUT_SLOT_DEFERS,
    FUT_PROGRAM = FREYA_FUT_SLOT_PROGRAM,
    FUT_TAG = FREYA_FUT_SLOT_TAG,
    FUT_OWNERSHIP = FREYA_FUT_SLOT_OWNERSHIP,
    FUT_COMPLETED_AT = FREYA_FUT_SLOT_COMPLETED_AT,
    FUT_SLOTS = FREYA_FUT_SLOTS
};

enum {
    OWN_OWNED = 0,
    OWN_DETACHED = 1,
    OWN_GROUP = 2,
    OWN_OBSERVED = 3
};

enum {
    FUT_PENDING = 0,
    FUT_RUNNING = 1,
    FUT_WAITING = 2,
    FUT_READY = 3,
    FUT_FAILED = 4,
    FUT_CANCELLED = 5
};

enum {
    PRIM_FRAME = 0,
    PRIM_TIMER = 1,
    PRIM_YIELD = 2,
    PRIM_CHANNEL_RECV = 3,
    PRIM_FILE_READ = 4,
    PRIM_CHANNEL_SEND = 5,
    PRIM_FILE_WRITE = 6,
    PRIM_HTTPS_GET = 7,
    PRIM_SELECT = 8,
    PRIM_TCP_CONNECT = FREYA_PRIM_TCP_CONNECT,
    PRIM_TCP_ACCEPT = FREYA_PRIM_TCP_ACCEPT,
    PRIM_PROCESS_COMMAND = FREYA_PRIM_PROCESS_COMMAND,
    PRIM_PROCESS_READ_PIPE = FREYA_PRIM_PROCESS_READ_PIPE,
    /* TaskGroup join: aux is the group handle. Appended
       after the process kinds so existing primitive numbers
       keep their meaning. */
    PRIM_TASK_GROUP_JOIN = 21
};

/* Blocking-select condition: one process-wide condition for
   the one waiter with no loop to park on, a select outside
   block_on_task. Channel state changes broadcast here (through
   channel_signal in vm_thread.c) in addition to waking the
   reactors registered on that channel. block_on_task itself
   parks on the VM's libuv loop, never here, so an async
   loop is woken only by its own timers, its own queued
   work,
   and the channels it registered interest on. */
#if defined(_WIN32)
static SRWLOCK reactor_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE reactor_cond = CONDITION_VARIABLE_INIT;
static uint64_t reactor_generation;
void freya_vm_reactor_signal(void) {
    AcquireSRWLockExclusive(&reactor_lock);
    reactor_generation++;
    WakeAllConditionVariable(&reactor_cond);
    ReleaseSRWLockExclusive(&reactor_lock);
}
static uint64_t reactor_generation_now(void) {
    uint64_t generation;
    AcquireSRWLockExclusive(&reactor_lock);
    generation = reactor_generation;
    ReleaseSRWLockExclusive(&reactor_lock);
    return generation;
}
/* Parks unless a signal arrived after generation was read, so
   a readiness signal between the readiness scan and the wait
   is never lost. */
static void reactor_wait_ms(uint64_t generation,
                            int64_t timeout_ms) {
    AcquireSRWLockExclusive(&reactor_lock);
    if (reactor_generation != generation) {
        ReleaseSRWLockExclusive(&reactor_lock);
        return;
    }
    if (timeout_ms < 0) {
        SleepConditionVariableSRW(&reactor_cond, &reactor_lock,
                                  INFINITE, 0);
    } else {
        SleepConditionVariableSRW(
            &reactor_cond, &reactor_lock,
            timeout_ms > 3600000 ? 3600000 : (DWORD)timeout_ms, 0);
    }
    ReleaseSRWLockExclusive(&reactor_lock);
}
#else
static pthread_mutex_t reactor_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reactor_cond = PTHREAD_COND_INITIALIZER;
static uint64_t reactor_generation;
void freya_vm_reactor_signal(void) {
    pthread_mutex_lock(&reactor_lock);
    reactor_generation++;
    pthread_cond_broadcast(&reactor_cond);
    pthread_mutex_unlock(&reactor_lock);
}
static uint64_t reactor_generation_now(void) {
    uint64_t generation;
    pthread_mutex_lock(&reactor_lock);
    generation = reactor_generation;
    pthread_mutex_unlock(&reactor_lock);
    return generation;
}
/* Parks unless a signal arrived after generation was read, so
   a readiness signal between the readiness scan and the wait
   is never lost. */
static void reactor_wait_ms(uint64_t generation,
                            int64_t timeout_ms) {
    pthread_mutex_lock(&reactor_lock);
    if (reactor_generation != generation) {
        pthread_mutex_unlock(&reactor_lock);
        return;
    }
    if (timeout_ms < 0) {
        pthread_cond_wait(&reactor_cond, &reactor_lock);
    } else {
        struct timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += (time_t)(timeout_ms / 1000);
        deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec++;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&reactor_cond, &reactor_lock,
                               &deadline);
    }
    pthread_mutex_unlock(&reactor_lock);
}
#endif

uint64_t freya_vm_reactor_generation(void) {
    return reactor_generation_now();
}

void freya_vm_reactor_wait(uint64_t generation, int64_t wait_ms) {
    reactor_wait_ms(generation, wait_ms);
}

static int64_t fut_state(FreyaValue future) {
    return future.array->items[FUT_STATE].integer_value;
}

static void fut_set_state(FreyaValue future, int64_t state) {
    future.array->items[FUT_STATE] = freya_value_integer(state);
}

static int64_t fut_ownership(FreyaValue future) {
    return future.array->items[FUT_OWNERSHIP].integer_value;
}

static void fut_set_ownership(FreyaValue future, int64_t ownership) {
    future.array->items[FUT_OWNERSHIP] =
        freya_value_integer(ownership);
}

static FreyaValue future_new(FreyaVm *vm, FreyaTypeKind kind) {
    FreyaValue future = freya_value_heap(kind, FUT_SLOTS);
    future.array->items[FUT_STATE] = freya_value_integer(FUT_PENDING);
    future.array->items[FUT_FUNCTION] = freya_value_integer(-1);
    future.array->items[FUT_PROGRAM] =
        freya_value_integer((int64_t)(uintptr_t)vm->program);
    future.array->items[FUT_TAG] =
        freya_value_integer(FREYA_FUTURE_STATE_TAG);
    future.array->items[FUT_OWNERSHIP] =
        freya_value_integer(OWN_OWNED);
    future.array->items[FUT_COMPLETED_AT] =
        freya_value_integer(0);
    return future;
}

void freya_vm_make_future(FreyaVm *vm, size_t index, size_t argc,
                          FreyaValue *closure_env) {
    const FreyaCompiledFunction *function = &vm->program->functions[index];
    FreyaValue future = future_new(vm, FREYA_TYPE_FUTURE);
    FreyaValue stack = freya_value_array_raw(function->max_locals);
    size_t filled = argc;
    size_t i;
    memcpy(stack.array->items, vm->stack + vm->stack_count - argc,
           argc * sizeof *stack.array->items);
    vm->stack_count -= argc;
    if (closure_env != NULL) {
        for (i = 0; i < function->capture_count; i++) {
            stack.array->items[argc + i] = freya_value_retain(
                closure_env->array->items[i + 1]);
        }
        filled += function->capture_count;
    }
    /* Locals past the arguments and captures start void. */
    memset(stack.array->items + filled, 0,
           (function->max_locals - filled) *
               sizeof *stack.array->items);
    future.array->items[FUT_STACK] = stack;
    future.array->items[FUT_STACK_COUNT] =
        freya_value_integer((int64_t)function->max_locals);
    future.array->items[FUT_FUNCTION] = freya_value_integer((int64_t)index);
    freya_vm_push(vm, future);
}

FreyaValue freya_vm_future_primitive(FreyaVm *vm, int primitive,
                                     FreyaValue aux, size_t enum_index) {
    FreyaValue future = future_new(vm, FREYA_TYPE_FUTURE);
    future.array->items[FUT_PRIMITIVE] = freya_value_integer(primitive);
    future.array->items[FUT_AUX] = aux;
    future.array->items[FUT_ENUM_INDEX] =
        freya_value_integer((int64_t)enum_index);
    return future;
}

int freya_vm_future_is_done(FreyaValue future) {
    int64_t state = fut_state(future);
    return state == FUT_READY || state == FUT_FAILED ||
           state == FUT_CANCELLED;
}

static void *primitive_channel(FreyaValue future) {
    int64_t primitive = future.array->items[FUT_PRIMITIVE].integer_value;
    FreyaValue aux = future.array->items[FUT_AUX];
    if (primitive == PRIM_CHANNEL_RECV) {
        return freya_vm_channel_identity(aux);
    }
    if (primitive == PRIM_CHANNEL_SEND &&
        aux.kind == FREYA_TYPE_ARRAY) {
        return freya_vm_channel_identity(aux.array->items[0]);
    }
    return NULL;
}

static FreyaChannelWaiters *channel_waiters_for(FreyaVm *vm,
                                                void *channel) {
    size_t i;
    for (i = 0; i < vm->channel_waiter_count; i++) {
        if (vm->channel_waiters[i].channel == channel) {
            return &vm->channel_waiters[i];
        }
    }
    if (vm->channel_waiter_count == vm->channel_waiter_capacity) {
        vm->channel_waiter_capacity =
            vm->channel_waiter_capacity == 0
                ? 4
                : vm->channel_waiter_capacity * 2;
        vm->channel_waiters = (FreyaChannelWaiters *)
            freya_vm_xrealloc(vm->channel_waiters,
                              vm->channel_waiter_capacity *
                                  sizeof *vm->channel_waiters);
    }
    {
        FreyaChannelWaiters *waiters =
            &vm->channel_waiters[vm->channel_waiter_count++];
        memset(waiters, 0, sizeof *waiters);
        waiters->channel = channel;
        return waiters;
    }
}

/* Finds the waiter entry for a channel without creating
   one, or NULL when this VM never queued a primitive for
   it. */
static FreyaChannelWaiters *channel_waiters_lookup(FreyaVm *vm,
                                                   void *channel) {
    size_t i;
    for (i = 0; i < vm->channel_waiter_count; i++) {
        if (vm->channel_waiters[i].channel == channel) {
            return &vm->channel_waiters[i];
        }
    }
    return NULL;
}

/* Counts a channel primitive entering or leaving the run
   queue, so an eager poll can tell whether an earlier
   primitive for the same channel and direction is still
   waiting for its first poll. Frame futures and other
   primitives are not counted. */
static void channel_run_queued(FreyaVm *vm, FreyaValue future,
                               int delta) {
    void *channel = primitive_channel(future);
    FreyaChannelWaiters *waiters;
    size_t *count;
    if (channel == NULL) {
        return;
    }
    waiters = delta > 0 ? channel_waiters_for(vm, channel)
                        : channel_waiters_lookup(vm, channel);
    if (waiters == NULL) {
        return;
    }
    count = future.array->items[FUT_PRIMITIVE].integer_value ==
                    PRIM_CHANNEL_SEND
                ? &waiters->send_run_queued
                : &waiters->recv_run_queued;
    if (delta > 0) {
        (*count)++;
    } else if (*count > 0) {
        (*count)--;
    }
}

/* Appends a future whose owned reference the caller transfers
   to the queue. Transferring instead of retain-then-release
   matters: releasing a future array buffers it as a possible
   cycle root, so requeueing thousands of waiting primitives by
   retain/release made the collector rescan them every turn. */
static void future_enqueue_owned(FreyaVm *vm, FreyaValue future) {
    if (freya_vm_future_is_done(future) ||
        future.array->items[FUT_QUEUED].integer_value != 0) {
        freya_value_release(future);
        return;
    }
    if (vm->run_queue_count == vm->run_queue_capacity) {
        vm->run_queue_capacity =
            vm->run_queue_capacity == 0 ? 16 : vm->run_queue_capacity * 2;
        vm->run_queue = (FreyaValue *)freya_vm_xrealloc(
            vm->run_queue,
            vm->run_queue_capacity * sizeof *vm->run_queue);
    }
    future.array->items[FUT_QUEUED] = freya_value_integer(1);
    vm->run_queue[vm->run_queue_count++] = future;
    channel_run_queued(vm, future, 1);
}

void freya_vm_future_enqueue(FreyaVm *vm, FreyaValue future) {
    if (freya_vm_future_is_done(future) ||
        future.array->items[FUT_QUEUED].integer_value != 0) {
        return;
    }
    future_enqueue_owned(vm, freya_value_retain(future));
}

static void wake_waiters(FreyaVm *vm, FreyaValue future) {
    FreyaValue waiters = future.array->items[FUT_WAITERS];
    size_t i;
    if (waiters.kind != FREYA_TYPE_ARRAY) {
        return;
    }
    future.array->items[FUT_WAITERS] = freya_value_void();
    for (i = 0; i < waiters.array->length; i++) {
        FreyaValue waiter = waiters.array->items[i];
        if (waiter.kind == FREYA_TYPE_FUTURE ||
            waiter.kind == FREYA_TYPE_TASK) {
            if (fut_state(waiter) == FUT_WAITING) {
                fut_set_state(waiter, FUT_PENDING);
            }
            /* The waiters array owned this reference; move it
               into the queue instead of retain/release. */
            waiters.array->items[i] = freya_value_void();
            future_enqueue_owned(vm, waiter);
        }
    }
    freya_value_release(waiters);
}

void freya_vm_future_complete(FreyaVm *vm, FreyaValue future,
                            FreyaValue result) {
    FreyaValue old = future.array->items[FUT_RESULT];
    future.array->items[FUT_RESULT] = result;
    freya_value_release(old);
    future.array->items[FUT_COMPLETED_AT] = freya_value_integer(
        (int64_t)++vm->future_completion_sequence);
    fut_set_state(future, FUT_READY);
    wake_waiters(vm, future);
}

void freya_vm_future_fail(FreyaVm *vm, FreyaValue future,
                        const char *message, int cancelled) {
    FreyaValue old = future.array->items[FUT_RESULT];
    future.array->items[FUT_RESULT] =
        freya_value_string(message, strlen(message));
    freya_value_release(old);
    future.array->items[FUT_COMPLETED_AT] = freya_value_integer(
        (int64_t)++vm->future_completion_sequence);
    fut_set_state(future, cancelled ? FUT_CANCELLED : FUT_FAILED);
    wake_waiters(vm, future);
}

/* Releases a suspended frame stack held by a future that will
   never resume (cancelled before starting, or failed). */
static void future_drop_stack(FreyaValue future) {
    FreyaValue stack = future.array->items[FUT_STACK];
    future.array->items[FUT_STACK] = freya_value_void();
    future.array->items[FUT_STACK_COUNT] = freya_value_integer(0);
    freya_value_release(stack);
    {
        FreyaValue waiting = future.array->items[FUT_WAITING_ON];
        future.array->items[FUT_WAITING_ON] = freya_value_void();
        freya_value_release(waiting);
    }
}

int freya_vm_task_cancel(FreyaVm *vm, FreyaValue task) {
    if (freya_vm_future_is_done(task) ||
        task.array->items[FUT_CANCEL].integer_value != 0) {
        /* Already done, or cancellation already requested:
           cancel reports whether this call requested it. */
        return 0;
    }
    task.array->items[FUT_CANCEL] = freya_value_integer(1);
    if (fut_state(task) == FUT_WAITING ||
        fut_state(task) == FUT_PENDING) {
        /* Wake it so the loop delivers the cancellation at its
           next poll instead of waiting for its dependency. */
        fut_set_state(task, FUT_PENDING);
        freya_vm_future_enqueue(vm, task);
    }
    return 1;
}

/* Drops done tasks from the retained list, releasing the
   scheduler reference so their futures return to the pool.
   Pending tasks keep their place and order: they are roots
   for the outermost block_on_task drop. Called only when
   the list is full, so the scan is amortized: after a
   compaction that frees at least half the list, that many
   spawns pass before the next scan, and one that frees
   less doubles the capacity first. */
static void compact_spawned(FreyaVm *vm) {
    size_t read;
    size_t write = 0;
    for (read = 0; read < vm->spawned_count; read++) {
        FreyaValue task = vm->spawned[read];
        if (freya_vm_future_is_done(task)) {
            freya_value_release(task);
        } else {
            vm->spawned[write++] = task;
        }
    }
    vm->spawned_count = write;
}

FreyaValue freya_vm_spawn(FreyaVm *vm, FreyaValue future, FreyaSpan span) {
    FreyaValue task;
    (void)span;
    task = freya_value_retain(future);
    task.kind = FREYA_TYPE_TASK;
    if (vm->spawned_count == vm->spawned_capacity &&
        vm->spawned_capacity >= 1024) {
        compact_spawned(vm);
    }
    if (vm->spawned_count == vm->spawned_capacity) {
        vm->spawned_capacity =
            vm->spawned_capacity == 0 ? 8 : vm->spawned_capacity * 2;
        vm->spawned = (FreyaValue *)freya_vm_xrealloc(
            vm->spawned,
            vm->spawned_capacity * sizeof *vm->spawned);
    }
    vm->spawned[vm->spawned_count++] = freya_value_retain(task);
    if (vm->stats != NULL &&
        vm->spawned_count >
            vm->stats->spawned_tasks_retained_peak) {
        vm->stats->spawned_tasks_retained_peak =
            vm->spawned_count;
    }
    freya_vm_future_enqueue(vm, task);
    freya_value_release(future);
    return task;
}

/* detach_task(task): the written decision to let a task run
   unobserved. It keeps running while block_on_task drives
   the loop; still pending at the outermost return it is
   cancelled and its cleanup failure or exit is suppressed,
   and a failure nobody observed is suppressed with it.
   Detaching a settled task, or detaching twice through a
   copy, is a no-op. */
void freya_vm_detach_task(FreyaVm *vm, FreyaValue task) {
    (void)vm;
    if (task.kind == FREYA_TYPE_TASK || task.kind == FREYA_TYPE_FUTURE) {
        fut_set_ownership(task, OWN_DETACHED);
    }
    freya_value_release(task);
}

void freya_vm_task_observe(FreyaValue future) {
    if ((future.kind == FREYA_TYPE_TASK ||
         future.kind == FREYA_TYPE_FUTURE) &&
        future.array->length > FUT_OWNERSHIP) {
        fut_set_ownership(future, OWN_OBSERVED);
    }
}

static FreyaTaskGroupState *task_group_lookup(FreyaVm *vm,
                                              int64_t handle) {
    if (handle < 1 || (uint64_t)handle > vm->task_group_count) {
        return NULL;
    }
    return &vm->task_groups[handle - 1];
}

static const char *task_group_state_name(int state) {
    switch (state) {
    case FREYA_TASK_GROUP_JOINING:
        return "joining";
    case FREYA_TASK_GROUP_JOINED:
        return "already joined";
    case FREYA_TASK_GROUP_DETACHED:
        return "already detached";
    default:
        return "open";
    }
}

int64_t freya_vm_task_group_new(FreyaVm *vm) {
    FreyaTaskGroupState *group;
    if (vm->task_group_count == vm->task_group_capacity) {
        vm->task_group_capacity =
            vm->task_group_capacity == 0
                ? 4
                : vm->task_group_capacity * 2;
        vm->task_groups = (FreyaTaskGroupState *)
            freya_vm_xrealloc(vm->task_groups,
                              vm->task_group_capacity *
                                  sizeof *vm->task_groups);
    }
    group = &vm->task_groups[vm->task_group_count];
    memset(group, 0, sizeof *group);
    group->state = FREYA_TASK_GROUP_OPEN;
    vm->task_group_count++;
    return (int64_t)vm->task_group_count;
}

/* group.spawn(future): registers the task with the group,
   which observes its outcome at join, and returns the
   must-use handle for its result or cancellation. Spawning
   through a copy of a group that is joining, joined, or
   detached is a runtime error: the checker consumes the
   group binding at join or detach_group, so only an alias
   reaches here. */
FreyaValue freya_vm_task_group_spawn(FreyaVm *vm, int64_t handle,
                                     FreyaValue future,
                                     FreyaSpan span) {
    FreyaTaskGroupState *group = task_group_lookup(vm, handle);
    FreyaValue task;
    if (group == NULL || group->state != FREYA_TASK_GROUP_OPEN) {
        char message[160];
        snprintf(message, sizeof message,
                 "cannot spawn into a task group that is %s",
                 group == NULL
                     ? "not a task group"
                     : task_group_state_name(group->state));
        freya_value_release(future);
        freya_vm_runtime_error(vm, span,
                               FREYA_DIAG_RUNTIME_CONCURRENCY,
                               message);
        return freya_value_void();
    }
    task = freya_vm_spawn(vm, future, span);
    /* The spawn may have reallocated the registry only if a
       cleanup ran; it cannot here, but look the group up
       again rather than holding the pointer across it. */
    group = task_group_lookup(vm, handle);
    fut_set_ownership(task, OWN_GROUP);
    if (group->count == group->capacity) {
        group->capacity =
            group->capacity == 0 ? 4 : group->capacity * 2;
        group->tasks = (FreyaValue *)freya_vm_xrealloc(
            group->tasks, group->capacity * sizeof *group->tasks);
    }
    group->tasks[group->count++] = freya_value_retain(task);
    return task;
}

/* The join future behind group.join(): awaiting it waits
   for every task the group spawned to settle. */
FreyaValue freya_vm_task_group_join(FreyaVm *vm, int64_t handle,
                                    FreyaSpan span) {
    FreyaTaskGroupState *group = task_group_lookup(vm, handle);
    if (group == NULL) {
        freya_vm_runtime_error(vm, span,
                               FREYA_DIAG_RUNTIME_CONCURRENCY,
                               "cannot join a value that is not "
                               "a task group");
        return freya_value_void();
    }
    return freya_vm_future_primitive(
        vm, PRIM_TASK_GROUP_JOIN, freya_value_integer(handle), 0);
}

/* detach_group(group): detaches every task the group
   spawned, as detach_task does for one. The group is
   consumed by the checker, so no task spawns into it
   afterwards; a spawn or join through a copy is a runtime
   error. */
void freya_vm_detach_group(FreyaVm *vm, FreyaValue group_value,
                           FreyaSpan span) {
    int64_t handle = 0;
    FreyaTaskGroupState *group;
    size_t i;
    if (group_value.kind == FREYA_TYPE_STRUCT &&
        group_value.struct_fields != NULL &&
        group_value.struct_fields[0].kind ==
            FREYA_TYPE_INTEGER) {
        handle = group_value.struct_fields[0].integer_value;
    }
    group = task_group_lookup(vm, handle);
    if (group == NULL) {
        freya_vm_runtime_error(vm, span,
                               FREYA_DIAG_RUNTIME_CONCURRENCY,
                               "detach_group expects a task group");
    } else if (group->state == FREYA_TASK_GROUP_JOINED ||
               group->state == FREYA_TASK_GROUP_JOINING) {
        char message[160];
        snprintf(message, sizeof message,
                 "cannot detach a task group that is %s",
                 task_group_state_name(group->state));
        freya_vm_runtime_error(vm, span,
                               FREYA_DIAG_RUNTIME_CONCURRENCY,
                               message);
    } else {
        group->state = FREYA_TASK_GROUP_DETACHED;
        for (i = 0; i < group->count; i++) {
            fut_set_ownership(group->tasks[i], OWN_DETACHED);
        }
    }
    freya_value_release(group_value);
}

/* VM finish: releases the task references every group
   retained and frees the registry. */
void freya_vm_task_groups_clear(FreyaVm *vm) {
    size_t g;
    for (g = 0; g < vm->task_group_count; g++) {
        FreyaTaskGroupState *group = &vm->task_groups[g];
        size_t i;
        for (i = 0; i < group->count; i++) {
            freya_value_release(group->tasks[i]);
        }
        free(group->tasks);
        group->tasks = NULL;
        group->count = 0;
        group->capacity = 0;
    }
    free(vm->task_groups);
    vm->task_groups = NULL;
    vm->task_group_count = 0;
    vm->task_group_capacity = 0;
}

/* File work: the read or write runs on the libuv
   threadpool through the reactor queue, and the
   after-work callback enqueues the future on the loop
   thread, so the event loop parks instead of polling and
   never blocks on file IO. The state is reference counted
   between the future slot and the queued work: cancelling
   detaches the slot reference and discards the result,
   queued work that has not started never runs, running
   work keeps the state alive until it finishes, and VM
   destroy with a read still in flight cannot free memory
   under it. The work callback touches only this state,
   never Freya values. */
typedef struct {
    FreyaMutex mutex;
    int done;
    int ok;
    int is_write;
    char *data;
    size_t length;
    char *error;
    char *path;
    size_t refcount;
} FileReadState;

static void file_state_release(void *argument) {
    FileReadState *state = (FileReadState *)argument;
    int last;
    freya_mutex_lock(&state->mutex);
    last = --state->refcount == 0;
    freya_mutex_unlock(&state->mutex);
    if (!last) {
        return;
    }
    free(state->data);
    free(state->error);
    free(state->path);
    freya_mutex_destroy(&state->mutex);
    free(state);
}

static void file_state_finish(FileReadState *state, int ok,
                              char *error) {
    freya_mutex_lock(&state->mutex);
    state->ok = ok;
    state->error = error;
    state->done = 1;
    freya_mutex_unlock(&state->mutex);
}

static void file_work(void *argument) {
    FileReadState *state = (FileReadState *)argument;
    FILE *file = fopen(state->path, state->is_write ? "wb" : "rb");
    if (file == NULL) {
        char *error = (char *)freya_xrealloc(NULL, 128);
        snprintf(error, 128, "%s: cannot open file", state->path);
        file_state_finish(state, 0, error);
        return;
    }
    if (state->is_write) {
        size_t written =
            fwrite(state->data, 1, state->length, file);
        int close_failed = fclose(file) != 0;
        if (written != state->length || close_failed) {
            char *error = (char *)freya_xrealloc(NULL, 128);
            snprintf(error, 128, "%s: cannot write file",
                     state->path);
            file_state_finish(state, 0, error);
        } else {
            file_state_finish(state, 1, NULL);
        }
        return;
    }
    {
        size_t capacity = 8192;
        size_t length = 0;
        char *data = (char *)freya_xrealloc(NULL, capacity);
        for (;;) {
            size_t got;
            if (length == capacity) {
                capacity *= 2;
                data = (char *)freya_xrealloc(data, capacity);
            }
            got = fread(data + length, 1, capacity - length, file);
            length += got;
            if (got == 0) {
                break;
            }
        }
        fclose(file);
        freya_mutex_lock(&state->mutex);
        state->data = data;
        state->length = length;
        freya_mutex_unlock(&state->mutex);
        file_state_finish(state, 1, NULL);
    }
}

/* Queues one file operation on the threadpool.
   The state carries two references, the future slot and
   the queued work; the slot holds the work handle, whose
   argument is the state. A queue failure (an invalid
   UV_THREADPOOL_SIZE before the pool initializes, or a
   libuv queue error) completes the future with the same
   Failure shape as an operation error, releases both
   state references, and consumes aux. Returns 1 when the
   work is queued and the future waits, 0 when it already
   completed. */
static int queue_primitive_work(FreyaVm *vm, FreyaValue future,
                                size_t enum_index,
                                FreyaWorkFn work,
                                FreyaWorkFn release_state,
                                void *state, FreyaValue aux) {
    FreyaWork *handle = NULL;
    const char *error = NULL;
    if (!freya_vm_reactor_queue_work(vm, future, work,
                                     release_state, state,
                                     &handle, &error)) {
        FreyaValue message =
            freya_value_string(error, strlen(error));
        freya_vm_future_complete(vm, future,
                        freya_value_enum(
                            vm->program->enums[enum_index], 1,
                            message));
        future.array->items[FUT_AUX] = freya_value_void();
        freya_value_release(aux);
        release_state(state); /* the queued-work reference */
        release_state(state); /* the slot reference */
        return 0;
    }
    future.array->items[FUT_AUX] = freya_value_ptr(handle);
    freya_value_release(aux);
    return 1;
}

/* Registers the join future as a waiter on one pending
   child, once: the child's completion enqueues the join,
   so the loop never polls it while children run. */
static void join_wait_on(FreyaVm *vm, FreyaValue join,
                         FreyaValue child) {
    FreyaValue waiters = child.array->items[FUT_WAITERS];
    size_t i;
    (void)vm;
    if (waiters.kind != FREYA_TYPE_ARRAY) {
        waiters = freya_value_array(0);
        child.array->items[FUT_WAITERS] = waiters;
    }
    for (i = 0; i < waiters.array->length; i++) {
        if (waiters.array->items[i].array == join.array) {
            return;
        }
    }
    freya_value_array_reserve(&waiters, waiters.array->length + 1);
    child.array->items[FUT_WAITERS] = waiters;
    waiters.array->items[waiters.array->length++] =
        freya_value_retain(join);
}

/* Polls a task-group join. The join settles only when every
   spawned task has settled: the first failure by completion
   order cancels the remaining tasks, their deferred
   cleanups run, and the join then fails with that first
   failure, chaining a sibling cleanup failure instead of
   suppressing it. Cancelling the join cancels every child
   the same way and settles cancelled once they settle.
   Returns 1 when the join future completed or failed, 0
   while children are still pending. */
static int poll_task_group_join(FreyaVm *vm, FreyaValue future,
                                FreyaSpan span) {
    int64_t handle =
        future.array->items[FUT_AUX].integer_value;
    FreyaTaskGroupState *group = task_group_lookup(vm, handle);
    size_t i;
    int pending = 0;
    const char *first_error = NULL;
    int64_t first_at = 0;
    (void)span;
    if (group == NULL) {
        freya_vm_future_fail(vm, future,
                             "cannot join a value that is not "
                             "a task group",
                             0);
        return 1;
    }
    if (group->state == FREYA_TASK_GROUP_DETACHED ||
        group->state == FREYA_TASK_GROUP_JOINED) {
        char message[160];
        snprintf(message, sizeof message,
                 "cannot join a task group that is %s",
                 task_group_state_name(group->state));
        freya_vm_future_fail(vm, future, message, 0);
        return 1;
    }
    group->state = FREYA_TASK_GROUP_JOINING;
    if (future.array->items[FUT_CANCEL].integer_value != 0) {
        group->cancelling = 1;
    }
    for (i = 0; i < group->count; i++) {
        FreyaValue child = group->tasks[i];
        if (!freya_vm_future_is_done(child)) {
            pending = 1;
        } else if (fut_state(child) == FUT_FAILED ||
                   fut_state(child) == FUT_CANCELLED) {
            int64_t at =
                child.array->items[FUT_COMPLETED_AT].integer_value;
            FreyaValue error = child.array->items[FUT_RESULT];
            if (first_error == NULL || at < first_at) {
                first_at = at;
                first_error = error.kind == FREYA_TYPE_STRING
                                  ? error.string->data
                                  : "task cancelled";
            }
        }
    }
    if (pending && (first_error != NULL || group->cancelling)) {
        /* First failure, or a cancelled join, cancels the
           remaining children; the join waits for their
           cleanups instead of settling over them. */
        for (i = 0; i < group->count; i++) {
            FreyaValue child = group->tasks[i];
            if (!freya_vm_future_is_done(child)) {
                freya_vm_task_cancel(vm, child);
            }
        }
    }
    if (pending) {
        for (i = 0; i < group->count; i++) {
            FreyaValue child = group->tasks[i];
            if (!freya_vm_future_is_done(child)) {
                join_wait_on(vm, future, child);
            }
        }
        return 0;
    }
    group->state = FREYA_TASK_GROUP_JOINED;
    for (i = 0; i < group->count; i++) {
        /* The join observed every outcome, including the
           failures after the first: none is reported again
           at the block_on_task boundary. */
        fut_set_ownership(group->tasks[i], OWN_OBSERVED);
    }
    if (group->cancelling && first_error == NULL) {
        group->join_failed = 1;
        snprintf(group->join_error, sizeof group->join_error,
                 "task cancelled");
        freya_vm_future_fail(vm, future, "task cancelled", 1);
        return 1;
    }
    if (first_error != NULL) {
        char message[1024];
        const char *cleanup_error = NULL;
        /* A sibling cancelled by the first failure whose
           cleanup also failed chains its message; the first
           failure stays the head of the report. */
        for (i = 0; i < group->count; i++) {
            FreyaValue child = group->tasks[i];
            FreyaValue error = child.array->items[FUT_RESULT];
            if ((fut_state(child) == FUT_FAILED ||
                 fut_state(child) == FUT_CANCELLED) &&
                child.array->items[FUT_CANCEL].integer_value != 0 &&
                error.kind == FREYA_TYPE_STRING &&
                strcmp(error.string->data, first_error) != 0 &&
                strcmp(error.string->data, "task cancelled") != 0) {
                cleanup_error = error.string->data;
                break;
            }
        }
        if (cleanup_error != NULL && !group->cancelling) {
            snprintf(message, sizeof message,
                     "%s (cleanup of a cancelled task in the "
                     "group also failed: %s)",
                     first_error, cleanup_error);
        } else {
            snprintf(message, sizeof message, "%s", first_error);
        }
        group->join_failed = 1;
        snprintf(group->join_error, sizeof group->join_error,
                 "%s", message);
        freya_vm_future_fail(vm, future, message,
                             group->cancelling &&
                                 strcmp(first_error,
                                        "task cancelled") == 0);
        return 1;
    }
    freya_vm_future_complete(vm, future, freya_value_void());
    return 1;
}

static int poll_primitive(FreyaVm *vm, FreyaValue future,
                          FreyaSpan span, int eager) {
    int64_t primitive = future.array->items[FUT_PRIMITIVE].integer_value;
    switch (primitive) {
    case PRIM_TIMER: {
        int64_t deadline =
            future.array->items[FUT_AUX].integer_value;
        if (freya_now_ms() >= deadline) {
            freya_vm_future_complete(vm, future, freya_value_void());
            return 1;
        }
        /* Arm the one-shot uv_timer; its callback enqueues
           this future at the deadline and block_on_task parks on
           the loop instead of scanning deadlines. Arming is
           idempotent, so a re-poll before the deadline (a
           wake for another readiness source) is harmless. */
        if (!freya_vm_reactor_timer_start(vm, future, deadline)) {
            freya_vm_future_fail(vm, future, "could not start a timer", 0);
            return 1;
        }
        return 0;
    }
    case PRIM_YIELD:
        freya_vm_future_complete(vm, future, freya_value_void());
        return 1;
    case PRIM_CHANNEL_RECV: {
        FreyaValue channel = future.array->items[FUT_AUX];
        FreyaValue value = freya_value_void();
        int closed = 0;
        size_t enum_index =
            (size_t)future.array->items[FUT_ENUM_INDEX].integer_value;
        if (vm->stats != NULL) {
            vm->stats->channel_primitive_polls++;
        }
        if ((eager ? freya_vm_channel_try_recv_eager
                   : freya_vm_channel_try_recv_value)(
                vm, channel, &value, &closed)) {
            freya_vm_future_complete(
                vm, future,
                freya_value_enum(vm->program->enums[enum_index], 0,
                                 value));
            return 1;
        }
        if (closed) {
            freya_vm_future_complete(
                vm, future,
                freya_value_enum(vm->program->enums[enum_index], 1,
                                 freya_value_void()));
            return 1;
        }
        return 0;
    }
    case PRIM_CHANNEL_SEND: {
        /* Aux is [channel, value, pending]. The first poll
           begins the send: it lands at once, fails on a closed
           channel, or waits as a native pending send (a full
           bounded channel, or a rendezvous channel with no
           receiver yet) that later polls resolve. The value is
           serialized once at begin, so waiting never re-copies
           or drops it. */
        FreyaValue aux = future.array->items[FUT_AUX];
        void *pending =
            (void *)(uintptr_t)aux.array->items[2].integer_value;
        int sent;
        if (vm->stats != NULL) {
            vm->stats->channel_primitive_polls++;
        }
        if (pending == NULL) {
            sent = (eager ? freya_vm_channel_send_begin_eager
                          : freya_vm_channel_send_begin)(
                vm, aux.array->items[0], aux.array->items[1], span,
                &pending);
            if (sent == -2) {
                /* Fairness refusal: the send did not begin,
                   so the aux value is intact for the
                   scheduler poll that begins it in order. */
                return 0;
            }
            if (sent == 0) {
                aux.array->items[2] =
                    freya_value_integer((int64_t)(uintptr_t)pending);
                return 0;
            }
        } else {
            sent = freya_vm_channel_send_poll(pending);
            if (sent == 0) {
                return 0;
            }
        }
        freya_vm_future_complete(vm, future,
                        freya_value_boolean(sent == 1));
        future.array->items[FUT_AUX] = freya_value_void();
        freya_value_release(aux);
        return 1;
    }
    case PRIM_FILE_READ:
    case PRIM_FILE_WRITE: {
        FreyaValue aux = future.array->items[FUT_AUX];
        FileReadState *state;
        size_t enum_index =
            (size_t)future.array->items[FUT_ENUM_INDEX].integer_value;
        int done;
        if (aux.kind == FREYA_TYPE_STRING ||
            aux.kind == FREYA_TYPE_ARRAY) {
            /* First poll queues the work. Read aux is the
               path; write aux is [path, text]. */
            FreyaValue path = primitive == PRIM_FILE_WRITE
                                  ? aux.array->items[0]
                                  : aux;
            state = (FileReadState *)freya_xrealloc(NULL, sizeof *state);
            memset(state, 0, sizeof *state);
            freya_mutex_init(&state->mutex);
            state->is_write = primitive == PRIM_FILE_WRITE;
            state->path =
                (char *)freya_xrealloc(NULL, path.string->length + 1);
            memcpy(state->path, path.string->data,
                   path.string->length + 1);
            if (state->is_write) {
                FreyaValue text = aux.array->items[1];
                state->data = (char *)freya_xrealloc(
                    NULL, text.string->length + 1);
                memcpy(state->data, text.string->data,
                       text.string->length);
                state->length = text.string->length;
            }
            state->refcount = 2; /* slot and queued work */
            return queue_primitive_work(vm, future, enum_index,
                                        file_work,
                                        file_state_release,
                                        state, aux)
                       ? 0
                       : 1;
        }
        state = (FileReadState *)freya_vm_reactor_work_argument(
            (FreyaWork *)freya_value_as_ptr(aux));
        freya_mutex_lock(&state->mutex);
        done = state->done;
        freya_mutex_unlock(&state->mutex);
        if (!done) {
            return 0;
        }
        if (state->ok) {
            FreyaValue payload =
                primitive == PRIM_FILE_WRITE
                    ? freya_value_integer((int64_t)state->length)
                    : freya_value_string(state->data,
                                         state->length);
            freya_vm_future_complete(
                vm, future,
                freya_value_enum(vm->program->enums[enum_index], 0,
                                 payload));
        } else {
            FreyaValue error = freya_value_string(
                state->error, strlen(state->error));
            freya_vm_future_complete(
                vm, future,
                freya_value_enum(vm->program->enums[enum_index], 1,
                                 error));
        }
        future.array->items[FUT_AUX] = freya_value_void();
        file_state_release(state); /* the slot reference */
        freya_vm_reactor_work_release(
            (FreyaWork *)freya_value_as_ptr(aux));
        return 1;
    }
    case PRIM_HTTPS_GET:
        return freya_vm_https_async_poll(vm, future);
    case PRIM_SELECT: {
        void *select =
            freya_value_as_ptr(future.array->items[FUT_AUX]);
        FreyaValue result = freya_value_void();
        const char *error = NULL;
        int tried =
            freya_vm_select_try(vm, select, &result, &error);
        if (tried == 0) {
            int64_t deadline = freya_vm_select_deadline(select);
            /* Wait on the reactor: interest on every case
               channel wakes this VM when a counterpart acts,
               and one uv_timer bounds the wait at the nearest
               after deadline. Registration and arming are
               idempotent across re-polls. Tracking lets VM
               destroy unregister a select abandoned pending. */
            freya_vm_select_reactor_interest(vm, select, 1);
            freya_vm_reactor_select_track(vm, select);
            if (deadline >= 0 &&
                !freya_vm_reactor_timer_start(vm, future,
                                              deadline)) {
                freya_vm_reactor_select_untrack(vm, select);
                future.array->items[FUT_AUX] = freya_value_void();
                freya_vm_select_destroy(select);
                freya_vm_future_fail(vm, future,
                            "could not start a timer", 0);
                return 1;
            }
            return 0;
        }
        freya_vm_reactor_timer_cancel(vm, future);
        freya_vm_reactor_select_untrack(vm, select);
        future.array->items[FUT_AUX] = freya_value_void();
        freya_vm_select_destroy(select);
        if (tried < 0) {
            freya_vm_future_fail(vm, future, error, 0);
        } else {
            freya_vm_future_complete(vm, future, result);
        }
        return 1;
    }
    default:
        if (primitive >= PRIM_TCP_CONNECT &&
            primitive <= PRIM_TCP_ACCEPT) {
            return freya_vm_tcp_async_poll(vm, future, span);
        }
        if (primitive >= PRIM_PROCESS_COMMAND &&
            primitive <= PRIM_PROCESS_READ_PIPE) {
            return freya_vm_process_async_poll(vm, future,
                                               span);
        }
        if (primitive == PRIM_TASK_GROUP_JOIN) {
            return poll_task_group_join(vm, future, span);
        }
        return 0;
    }
}

/* Eager poll at the AWAIT point, for channel send/recv
   primitives only. A transfer that can proceed now
   completes in the awaiting frame instead of suspending
   it, enqueueing the primitive, and resuming a turn later.
   Anything that would jump an earlier waiter, and every
   other future kind, reports 0 and the caller suspends
   exactly as before. A queued primitive already has its
   place in scheduler order and is never polled early; a
   cancelled one keeps its cancellation. Creation stays
   lazy: nothing here runs until the AWAIT. */
int freya_vm_future_eager_channel_poll(FreyaVm *vm,
                                       FreyaValue future,
                                       FreyaSpan span) {
    int64_t primitive =
        future.array->items[FUT_PRIMITIVE].integer_value;
    void *channel;
    FreyaChannelWaiters *waiters;
    if (primitive != PRIM_CHANNEL_RECV &&
        primitive != PRIM_CHANNEL_SEND) {
        return 0;
    }
    if (fut_state(future) != FUT_PENDING ||
        future.array->items[FUT_CANCEL].integer_value != 0 ||
        future.array->items[FUT_QUEUED].integer_value != 0) {
        return 0;
    }
    channel = primitive_channel(future);
    if (channel == NULL) {
        return 0;
    }
    waiters = channel_waiters_lookup(vm, channel);
    if (waiters != NULL) {
        if (primitive == PRIM_CHANNEL_RECV &&
            (waiters->recv_run_queued > 0 ||
             waiters->recv_head < waiters->recv_count)) {
            return 0;
        }
        if (primitive == PRIM_CHANNEL_SEND &&
            waiters->send_run_queued > 0) {
            return 0;
        }
    }
    return poll_primitive(vm, future, span, 1);
}

static void capture_cleanup_failure(FreyaVm *vm,
                                    FreyaDiagMark diags_before);

/* Polls one async frame future. The caller has checked that it
   is pending and not cancelled. */
FREYA_CALLS_GENERATED_CODE
static void poll_frame(FreyaVm *vm, FreyaValue future, FreyaSpan span) {
    FreyaValue *saved_stack;
    size_t saved_count;
    size_t saved_capacity;
    FreyaVmFrame *saved_frames;
    size_t saved_frames_capacity;
    size_t saved_frame_count;
    size_t saved_depth;
    FreyaValue saved_result;
    int saved_suspended;
    FreyaVmDefer *saved_defers;
    size_t saved_defer_count;
    size_t saved_defer_capacity;
    FreyaValue stack_array;
    size_t count;
    size_t capacity;
    FreyaValue *buffer;
    size_t function_index;
    FreyaDiagMark diags_before;
    int started;
    FreyaValue resume_value = freya_value_void();
    int resume_error = 0;
    char resume_message[512];
    size_t i;
    int shell_owned = 1;

    /* Deliver the awaited result or error, when resuming. */
    started = future.array->items[FUT_STARTED].integer_value != 0;
    if (started) {
        FreyaValue waiting = future.array->items[FUT_WAITING_ON];
        if (waiting.kind == FREYA_TYPE_FUTURE ||
            waiting.kind == FREYA_TYPE_TASK) {
            if (fut_state(waiting) == FUT_READY) {
                resume_value =
                    freya_value_retain(waiting.array->items[FUT_RESULT]);
            } else {
                FreyaValue error = waiting.array->items[FUT_RESULT];
                resume_error = 1;
                if (error.kind == FREYA_TYPE_STRING) {
                    size_t length = error.string->length;
                    if (length >= sizeof resume_message) {
                        length = sizeof resume_message - 1;
                    }
                    memcpy(resume_message, error.string->data, length);
                    resume_message[length] = '\0';
                } else {
                    snprintf(resume_message, sizeof resume_message,
                             "awaited task was cancelled");
                }
            }
            future.array->items[FUT_WAITING_ON] = freya_value_void();
            freya_vm_task_observe(waiting);
            freya_value_release(waiting);
        }
    }

    saved_stack = vm->stack;
    saved_count = vm->stack_count;
    saved_capacity = vm->stack_capacity;
    saved_frame_count = vm->frame_count;
    saved_frames = vm->poll_saved_frames;
    saved_frames_capacity = vm->poll_saved_frames_capacity;
    vm->poll_saved_frames = NULL;
    vm->poll_saved_frames_capacity = 0;
    if (saved_frames_capacity < saved_frame_count) {
        saved_frames_capacity =
            saved_frame_count == 0 ? 1 : saved_frame_count;
        saved_frames = (FreyaVmFrame *)freya_vm_xrealloc(
            saved_frames,
            saved_frames_capacity * sizeof *saved_frames);
    }
    memcpy(saved_frames, vm->frames,
           saved_frame_count * sizeof *saved_frames);
    saved_depth = vm->call_depth;
    saved_result = vm->result;
    saved_suspended = vm->suspended;
    saved_defers = vm->defers;
    saved_defer_count = vm->defer_count;
    saved_defer_capacity = vm->defer_capacity;
    vm->defers = NULL;
    vm->defer_count = 0;
    vm->defer_capacity = 0;
    {
        FreyaValue task_defers = future.array->items[FUT_DEFERS];
        FreyaVmDefer *scratch = vm->gen_scratch_defers;
        size_t scratch_capacity =
            vm->gen_scratch_defers_capacity;
        future.array->items[FUT_DEFERS] = freya_value_void();
        vm->gen_scratch_defers = NULL;
        vm->gen_scratch_defers_capacity = 0;
        freya_vm_defers_unpack_into(vm, task_defers, scratch,
                                    scratch_capacity);
    }

    stack_array = future.array->items[FUT_STACK];
    count = (size_t)future.array->items[FUT_STACK_COUNT].integer_value;
    capacity = count < 256 ? 256 : count;
    buffer = vm->poll_stack;
    vm->poll_stack = NULL;
    if (vm->poll_stack_capacity < capacity) {
        buffer = (FreyaValue *)freya_vm_xrealloc(
            buffer, capacity * sizeof *buffer);
    } else {
        capacity = vm->poll_stack_capacity;
    }
    vm->poll_stack_capacity = 0;
    memcpy(buffer, stack_array.array->items, count * sizeof *buffer);
    /* Void the heap slots so the shell, kept to hold the
       stack again at the next suspend, does not release the
       transferred values a second time. */
    memset(stack_array.array->items, 0, count * sizeof *buffer);
    future.array->items[FUT_STACK] = freya_value_void();
    fut_set_state(future, FUT_RUNNING);
    future.array->items[FUT_STARTED] = freya_value_integer(1);

    vm->stack = buffer;
    vm->stack_count = count;
    vm->stack_capacity = capacity;
    function_index = (size_t)future.array->items[FUT_FUNCTION].integer_value;
    vm->frames[0].function = &vm->program->functions[function_index];
    vm->frames[0].ip = (size_t)future.array->items[FUT_IP].integer_value;
    vm->frames[0].base = 0;
    vm->frames[0].writeback_slot = (size_t)-1;
    vm->frames[0].writeback_value = NULL;
    vm->frame_count = 1;
    vm->call_depth = saved_depth + 1;
    vm->suspended = 0;
    vm->yield_value = freya_value_void();
    diags_before = freya_diag_mark(vm->diags);

    if (resume_error) {
        /* Fail at the await point without running more code:
           release the frame below through the failure path. */
        freya_vm_runtime_error(
            vm,
            vm->frames[0].function->chunk
                .spans[vm->frames[0].ip > 0 ? vm->frames[0].ip - 1
                                            : 0],
                                                FREYA_DIAG_RUNTIME_CONCURRENCY,
            resume_message);
    } else {
        if (started) {
            freya_vm_push(vm, resume_value);
        }
        vm->call_counts[function_index]++;
        freya_vm_maybe_compile(vm, function_index);
        if (vm->options.jit != NULL && vm->options.jit_enabled &&
            vm->jit_codes[function_index] != NULL &&
            vm->options.jit->code_kind(vm->jit_codes[function_index]) ==
                FREYA_JIT_GENERAL) {
            const FreyaCompiledFunction *function =
                &vm->program->functions[function_index];
            size_t need = function->max_locals +
                          vm->options.jit->code_max_stack(
                              vm->jit_codes[function_index]) +
                          64;
            FreyaJitFrame jit_frame;
            if (vm->stack_capacity < need) {
                vm->stack = (FreyaValue *)freya_vm_xrealloc(
                    vm->stack, need * sizeof *vm->stack);
                vm->stack_capacity = need;
            }
            memset(&jit_frame, 0, sizeof jit_frame);
            jit_frame.slots = vm->stack;
            jit_frame.sp = vm->stack + vm->stack_count;
            jit_frame.capacity = vm->stack_capacity;
            jit_frame.locals = function->max_locals;
            jit_frame.function_index = function_index;
            jit_frame.result = freya_value_void();
            jit_frame.yield_value = freya_value_void();
            jit_frame.count_ptr = &vm->stack_count;
            jit_frame.resume_offset =
                (size_t)future.array->items[FUT_IP].integer_value;
            if (vm->stats != NULL) {
                vm->stats->jit_calls++;
            }
            vm->options.jit->code_general_entry(
                vm->jit_codes[function_index])(&vm->jit_ctx, &jit_frame);
            vm->stack = jit_frame.slots;
            vm->stack_capacity = jit_frame.capacity;
            vm->stack_count =
                (size_t)(jit_frame.sp - jit_frame.slots);
            if (jit_frame.suspended) {
                vm->suspended = 1;
                vm->yield_value = jit_frame.yield_value;
                vm->frames[0].ip = jit_frame.resume_offset;
            } else {
                /* Before deferred cleanups below run. */
                freya_vm_restore_borrowed_dynamic(
                    vm->stack, vm->stack_count);
                freya_vm_translate_jit_error(vm);
                if (jit_frame.returned) {
                    vm->result = jit_frame.result;
                }
            }
        } else {
            freya_vm_execute(vm, 0);
        }
    }

    if (vm->suspended && vm->failed) {
        /* A generator-drop finalizer failed or exited between
           the await suspending and this poll resuming: the task
           fails with that outcome instead of waiting. */
        freya_value_release(vm->yield_value);
        vm->yield_value = freya_value_void();
        vm->suspended = 0;
    }
    if (vm->suspended) {
        /* Awaited a pending future: record the wait, register as
           a waiter, and enqueue the dependency. */
        FreyaValue awaited = vm->yield_value;
        FreyaValue suspended_stack;
        if (stack_array.array->capacity >= vm->stack_count) {
            suspended_stack = stack_array;
            suspended_stack.array->length = vm->stack_count;
        } else {
            freya_value_release(stack_array);
            suspended_stack =
                freya_value_array_raw(vm->stack_count);
        }
        shell_owned = 0;
        memcpy(suspended_stack.array->items, vm->stack,
               vm->stack_count * sizeof *suspended_stack.array->items);
        future.array->items[FUT_STACK] = suspended_stack;
        future.array->items[FUT_STACK_COUNT] =
            freya_value_integer((int64_t)vm->stack_count);
        future.array->items[FUT_IP] =
            freya_value_integer((int64_t)vm->frames[0].ip);
        vm->yield_value = freya_value_void();
        vm->suspended = 0;
        if (future.array->items[FUT_CANCEL].integer_value == 0) {
            future.array->items[FUT_DEFERS] =
                freya_vm_defers_pack(vm);
        }
        if (future.array->items[FUT_CANCEL].integer_value != 0) {
            FreyaDiagMark cleanup_before =
                freya_diag_mark(vm->diags);
            freya_vm_defer_run_all(vm);
            capture_cleanup_failure(vm, cleanup_before);
            freya_value_release(awaited);
            future_drop_stack(future);
            if (vm->cancel_cleanup_failed) {
                char message[512];
                snprintf(message, sizeof message, "%s",
                         vm->cancel_cleanup_error);
                vm->cancel_cleanup_failed = 0;
                freya_vm_future_fail(vm, future, message, 0);
            } else {
                freya_vm_future_fail(vm, future, "task cancelled",
                                     1);
            }
        } else {
            FreyaValue waiters;
            future.array->items[FUT_WAITING_ON] = awaited;
            fut_set_state(future, FUT_WAITING);
            waiters = awaited.array->items[FUT_WAITERS];
            if (waiters.kind != FREYA_TYPE_ARRAY) {
                waiters = freya_value_array(0);
                awaited.array->items[FUT_WAITERS] = waiters;
            }
            /* Append this future to the waiters array in place:
               copying the array per waiter made many waiters on
               one future quadratic. The array is owned by the
               awaited future slot; reserve may move it, so the
               slot is refreshed before the store. */
            freya_value_array_reserve(&waiters,
                                      waiters.array->length + 1);
            awaited.array->items[FUT_WAITERS] = waiters;
            waiters.array->items[waiters.array->length++] =
                freya_value_retain(future);
            freya_vm_future_enqueue(vm, awaited);
        }
    } else if (vm->failed && !vm->exited) {
        freya_vm_defer_run_all(vm);
        /* Capture the error into the future and clear the VM
           failure: the loop keeps running other tasks, and the
           error re-raises where it is observed. */
        char message[512];
        snprintf(message, sizeof message, "asynchronous task failed");
        if (vm->diags->items.count >
            diags_before.items_count) {
            FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                &vm->diags->items, vm->diags->items.count - 1);
            snprintf(message, sizeof message, "%s", diag->message);
            freya_diag_rollback(vm->arena, vm->diags,
                                diags_before);
        }
        i = vm->stack_count;
        while (i > 0) {
            i--;
            freya_value_release(vm->stack[i]);
        }
        vm->failed = 0;
        freya_vm_future_fail(vm, future, message, 0);
    } else if (vm->exited) {
        freya_vm_defer_run_all(vm);
        i = vm->stack_count;
        while (i > 0) {
            i--;
            freya_value_release(vm->stack[i]);
        }
        freya_vm_future_fail(vm, future, "task exited", 0);
        /* vm->failed and vm->exited stay set: exit in a task
           exits the program, and block_on_task observes it. */
    } else {
        FreyaDiagMark cleanup_before = freya_diag_mark(vm->diags);
        FreyaValue result;
        freya_vm_defer_run_all(vm);
        capture_cleanup_failure(vm, cleanup_before);
        result = vm->result;
        vm->result = freya_value_void();
        i = vm->stack_count;
        while (i > 0) {
            i--;
            freya_value_release(vm->stack[i]);
        }
        if (vm->cancel_cleanup_failed) {
            char message[512];
            snprintf(message, sizeof message, "%s",
                     vm->cancel_cleanup_error);
            vm->cancel_cleanup_failed = 0;
            freya_value_release(result);
            freya_vm_future_fail(vm, future, message, 0);
        } else if (vm->exited) {
            freya_value_release(result);
            freya_vm_future_fail(vm, future, "task exited", 0);
        } else {
            freya_vm_future_complete(vm, future, result);
        }
    }

    if (shell_owned) {
        /* The task finished, failed, or exited without
           suspending, so the shell never held the stack
           again. */
        freya_value_release(stack_array);
    }
    if (vm->poll_stack == NULL) {
        vm->poll_stack = vm->stack;
        vm->poll_stack_capacity = vm->stack_capacity;
    } else {
        free(vm->stack);
    }
    vm->stack = saved_stack;
    vm->stack_count = saved_count;
    vm->stack_capacity = saved_capacity;
    memcpy(vm->frames, saved_frames,
           saved_frame_count * sizeof *saved_frames);
    if (vm->poll_saved_frames == NULL) {
        vm->poll_saved_frames = saved_frames;
        vm->poll_saved_frames_capacity = saved_frames_capacity;
    } else {
        free(saved_frames);
    }
    vm->frame_count = saved_frame_count;
    vm->call_depth = saved_depth;
    if (!vm->exited) {
        vm->result = saved_result;
    } else {
        freya_value_release(saved_result);
    }
    vm->suspended = saved_suspended;
    if (vm->gen_scratch_defers == NULL) {
        vm->gen_scratch_defers = vm->defers;
        vm->gen_scratch_defers_capacity = vm->defer_capacity;
    } else {
        free(vm->defers);
    }
    vm->defers = saved_defers;
    vm->defer_count = saved_defer_count;
    vm->defer_capacity = saved_defer_capacity;
    (void)span;
}

/* Polls one future; returns 1 when it made progress (ran a
   frame, completed, or failed), 0 when it needs no requeue,
   and -1 when a primitive is still waiting on readiness and
   block_on_task must requeue it for the next turn. block_on_task parks
   on the reactor between turns when nothing progressed, so
   readiness is signaled, never polled. */
/* Cancels a primitive future's native wait, so a cancelled
   task's wait never completes or delivers later: a select
   drops its interest, its deadline timer, and any unlanded
   pending send; an async send unlinks its pending send; a
   timer stops its uv_timer; queued file work that has
   not started is cancelled and never runs, while work
   already running is detached and its result discarded
   when it finishes (the blocking work itself is not
   interrupted); an HTTPS transfer leaves the libcurl
   multi handle mid-transfer for real; an async process
   wait, read, or write leaves its child running, and an
   async command kills and discards its child. The future
   fails
   cancelled at once, without
   waiting for any close callback; deferred cleanup runs in
   the cancelling poll, never in a libuv callback. A
   channel receive keeps its waiter-queue place until it
   completes or the VM finishes, as before. */
static void primitive_cancel(FreyaVm *vm, FreyaValue future) {
    int64_t primitive =
        future.array->items[FUT_PRIMITIVE].integer_value;
    FreyaValue aux = future.array->items[FUT_AUX];
    if (primitive == PRIM_TIMER) {
        freya_vm_reactor_timer_cancel(vm, future);
        freya_vm_future_fail(vm, future, "task cancelled", 1);
    } else if (primitive == PRIM_HTTPS_GET) {
        freya_vm_https_async_cancel(vm, future);
    } else if ((primitive == PRIM_FILE_READ ||
                primitive == PRIM_FILE_WRITE) &&
               aux.kind == FREYA_TYPE_PTR) {
        FreyaWork *work = (FreyaWork *)freya_value_as_ptr(aux);
        future.array->items[FUT_AUX] = freya_value_void();
        freya_vm_reactor_work_cancel(work);
        file_state_release(
            freya_vm_reactor_work_argument(work));
        freya_vm_reactor_work_release(work);
        freya_vm_future_fail(vm, future, "task cancelled", 1);
    } else if (primitive == PRIM_SELECT &&
               aux.kind == FREYA_TYPE_PTR) {
        freya_vm_reactor_timer_cancel(vm, future);
        freya_vm_reactor_select_untrack(
            vm, freya_value_as_ptr(aux));
        future.array->items[FUT_AUX] = freya_value_void();
        freya_vm_select_destroy(freya_value_as_ptr(aux));
        freya_vm_future_fail(vm, future, "task cancelled", 1);
    } else if (primitive >= PRIM_TCP_CONNECT &&
               primitive <= PRIM_TCP_ACCEPT) {
        freya_vm_tcp_async_cancel(vm, future);
    } else if (primitive >= PRIM_PROCESS_COMMAND &&
               primitive <= PRIM_PROCESS_READ_PIPE) {
        freya_vm_process_async_cancel(vm, future);
    } else if (primitive == PRIM_CHANNEL_SEND &&
               aux.kind == FREYA_TYPE_ARRAY) {
        void *pending =
            (void *)(uintptr_t)aux.array->items[2].integer_value;
        /* A send cancelled while still in the run queue
           leaves the run-queued count here: voiding the aux
           below erases the channel identity the scheduler
           pop would have counted down. A send waiting in a
           channel waiter queue is not in the run queue and
           was already counted down when it left it. */
        if (future.array->items[FUT_QUEUED].integer_value != 0) {
            size_t q;
            for (q = vm->run_queue_head;
                 q < vm->run_queue_count; q++) {
                if (vm->run_queue[q].array == future.array) {
                    channel_run_queued(vm, future, -1);
                    break;
                }
            }
        }
        future.array->items[FUT_AUX] = freya_value_void();
        if (pending != NULL) {
            freya_vm_channel_send_cancel(pending);
        }
        freya_value_release(aux);
        freya_vm_future_fail(vm, future, "task cancelled", 1);
    }
}

/* Captures a deferred-cleanup failure the VM just recorded
   into the cancel-cleanup fields, rolling its diagnostic
   back so the failure travels in the cancelled task's
   future instead of poisoning the loop. The first cleanup
   failure wins. An exit is not captured: it stays set and
   ends the program, except where the caller explicitly
   suppresses it for a detached task. */
static void capture_cleanup_failure(FreyaVm *vm,
                                    FreyaDiagMark diags_before) {
    if (!vm->failed || vm->exited) {
        return;
    }
    if (!vm->cancel_cleanup_failed) {
        vm->cancel_cleanup_failed = 1;
        snprintf(vm->cancel_cleanup_error,
                 sizeof vm->cancel_cleanup_error,
                 "deferred cleanup failed");
        if (vm->diags->items.count > diags_before.items_count) {
            FreyaDiag *diag = (FreyaDiag *)freya_vec_get(
                &vm->diags->items, vm->diags->items.count - 1);
            snprintf(vm->cancel_cleanup_error,
                     sizeof vm->cancel_cleanup_error, "%s",
                     diag->message);
        }
    }
    freya_diag_rollback(vm->arena, vm->diags, diags_before);
    vm->failed = 0;
}

/* Runs one cancelled frame future's deferred cleanups
   against its suspended stack, in reverse local-declaration
   order. When the VM already carries an outcome, cleanup
   failure is suppressed under it; otherwise the first
   cleanup failure is captured for the cancelled task's
   future, so cancellation never silently swallows it. */
static void cancel_frame_defers(FreyaVm *vm, FreyaValue future) {
    FreyaValue task_defers = future.array->items[FUT_DEFERS];
    FreyaValue stack_array = future.array->items[FUT_STACK];
    size_t count =
        (size_t)future.array->items[FUT_STACK_COUNT].integer_value;
    int had_failed = vm->failed;
    int had_exited = vm->exited;
    int suppress = had_failed || had_exited;
    FreyaDiagMark diags_before = freya_diag_mark(vm->diags);
    future.array->items[FUT_DEFERS] = freya_value_void();
    future.array->items[FUT_STACK] = freya_value_void();
    future.array->items[FUT_STACK_COUNT] =
        freya_value_integer(0);
    if (suppress) {
        vm->failed = 1; /* original outcome wins */
    }
    freya_vm_defer_run_saved(vm, stack_array, count, task_defers);
    if (suppress) {
        /* Restore the original outcome; a cleanup exit
           that replaced it stays set. */
        if (!vm->exited || had_exited) {
            vm->failed = had_failed;
            vm->exited = had_exited;
        }
    } else {
        capture_cleanup_failure(vm, diags_before);
    }
    freya_value_release(task_defers);
    freya_value_release(stack_array);
}

/* Cancels the wait chain under a cancelled task: the
   intermediate frame futures it awaits (an async wrapper
   awaiting a read_async frame awaiting the TCP primitive,
   say) and the primitive at the end. Cancelling only the
   first waiting future left the operation armed: a
   cancelled accept kept waiting and took the next
   connection from the accept that replaced it. Propagation
   stops at a spawned task, which runs independently of its
   awaiter, and at a future with other waiters, which other
   tasks still await; both keep their operation. Frames
   cancel innermost first, so deferred cleanups run in
   nesting order before the task's own. */
static void cancel_waiting_chain(FreyaVm *vm, FreyaValue future) {
    FreyaValue *chain = NULL;
    size_t count = 0;
    size_t capacity = 0;
    FreyaValue at = future;
    size_t i;
    for (;;) {
        FreyaValue waiting = at.array->items[FUT_WAITING_ON];
        FreyaValue waiters;
        if (waiting.kind != FREYA_TYPE_FUTURE) {
            break; /* a spawned task or no wait: independent */
        }
        waiters = waiting.array->items[FUT_WAITERS];
        if (waiters.kind == FREYA_TYPE_ARRAY &&
            waiters.array->length > 1) {
            break; /* shared with other awaiters */
        }
        if (count == capacity) {
            capacity = capacity == 0 ? 8 : capacity * 2;
            chain = (FreyaValue *)freya_vm_xrealloc(
                chain, capacity * sizeof *chain);
        }
        chain[count++] = waiting;
        if (waiting.array->items[FUT_PRIMITIVE].integer_value !=
            PRIM_FRAME) {
            break; /* the primitive at the end of the chain */
        }
        at = waiting;
    }
    for (i = count; i-- > 0;) {
        FreyaValue link = chain[i];
        if (freya_vm_future_is_done(link)) {
            continue;
        }
        if (link.array->items[FUT_PRIMITIVE].integer_value !=
            PRIM_FRAME) {
            primitive_cancel(vm, link);
        } else {
            cancel_frame_defers(vm, link);
            future_drop_stack(link);
            freya_vm_future_fail(vm, link, "task cancelled", 1);
        }
    }
    free(chain);
}

static int poll_future(FreyaVm *vm, FreyaValue future,
                       FreyaSpan span) {
    if (freya_vm_future_is_done(future) ||
        fut_state(future) == FUT_RUNNING) {
        return 0;
    }
    if (future.array->items[FUT_CANCEL].integer_value != 0) {
        if (future.array->items[FUT_PRIMITIVE].integer_value ==
            PRIM_TASK_GROUP_JOIN) {
            /* A cancelled join cancels its children and
               settles only once they settle, so their
               cleanups run inside the join's outcome. */
            if (!poll_task_group_join(vm, future, span)) {
                fut_set_state(future, FUT_WAITING);
                return -1;
            }
            return 1;
        }
        cancel_waiting_chain(vm, future);
        primitive_cancel(vm, future);
        if (freya_vm_future_is_done(future)) {
            vm->cancel_cleanup_failed = 0;
            return 1;
        }
        /* A started task cancelled while waiting still runs its
           deferred cleanups against its suspended stack, in
           reverse local-declaration order. A cleanup failure
           becomes the task's failure; plain cancellation
           fails it cancelled. */
        cancel_frame_defers(vm, future);
        if (vm->cancel_cleanup_failed) {
            char message[512];
            snprintf(message, sizeof message, "%s",
                     vm->cancel_cleanup_error);
            vm->cancel_cleanup_failed = 0;
            freya_vm_future_fail(vm, future, message, 0);
        } else {
            freya_vm_future_fail(vm, future, "task cancelled", 1);
        }
        return 1;
    }
    if (future.array->items[FUT_PRIMITIVE].integer_value != PRIM_FRAME) {
        if (!poll_primitive(vm, future, span, 0)) {
            fut_set_state(future, FUT_WAITING);
            return -1;
        }
        return 1;
    }
    poll_frame(vm, future, span);
    return 1;
}

/* Channel waiter queues. A send or recv primitive that proves
   not ready waits in its channel's FIFO queue instead of the
   run queue. block_on_task rechecks only the head of each direction
   after a turn and after a reactor wake: a full channel rejects
   every other sender and an empty channel rejects every other
   receiver, so polling all waiters each turn is quadratic in
   the waiter count, while head-only recheck is one failed poll
   per channel direction per turn plus one poll per completion. */
/* Pushes an owned primitive future onto a waiter queue. The
   queued flag stays set while it waits, so awaiting or spawning
   it again cannot also enter it in the run queue. */
static void channel_waiter_push(FreyaVm *vm, FreyaValue future,
                                void *channel, int64_t primitive) {
    FreyaChannelWaiters *waiters = channel_waiters_for(vm, channel);
    FreyaValue **items;
    size_t *count;
    size_t *capacity;
    if (primitive == PRIM_CHANNEL_SEND) {
        items = &waiters->senders;
        count = &waiters->send_count;
        capacity = &waiters->send_capacity;
    } else {
        items = &waiters->receivers;
        count = &waiters->recv_count;
        capacity = &waiters->recv_capacity;
    }
    if (*count == *capacity) {
        *capacity = *capacity == 0 ? 16 : *capacity * 2;
        *items = (FreyaValue *)freya_vm_xrealloc(
            *items, *capacity * sizeof **items);
    }
    future.array->items[FUT_QUEUED] = freya_value_integer(1);
    (*items)[(*count)++] = future;
    /* Per-VM interest: a counterpart send, receive, or close
       on this channel wakes this VM's reactor through
       uv_async, and no other parked VM. Removed when the
       waiter completes or the VM finishes. Registration
       after the not-ready poll cannot lose a wakeup:
       block_on_task rechecks waiter heads after the turn, and a
       signal after that leaves the async handle pending, so
       the parking uv_run returns at once. */
    freya_vm_channel_interest_add(channel,
                                  freya_vm_reactor_ensure(vm));
    if (primitive == PRIM_CHANNEL_RECV) {
        freya_vm_channel_async_recv_interest(
            future.array->items[FUT_AUX], 1);
    }
}

/* Rechecks one direction queue: polls the head while it
   completes, stops at the first still-not-ready head. Returns
   1 when any waiter completed. */
static int recheck_waiter_queue(FreyaVm *vm, void *channel,
                                FreyaValue *items,
                                size_t *head, size_t *count,
                                FreyaSpan span) {
    int progressed = 0;
    while (*head < *count && !vm->exited) {
        FreyaValue next = items[*head];
        int polled;
        next.array->items[FUT_QUEUED] = freya_value_integer(0);
        polled = poll_future(vm, next, span);
        if (polled < 0) {
            next.array->items[FUT_QUEUED] = freya_value_integer(1);
            break;
        }
        freya_vm_channel_interest_remove(channel, vm->reactor);
        if (next.array->items[FUT_PRIMITIVE].integer_value ==
            PRIM_CHANNEL_RECV) {
            freya_vm_channel_async_recv_interest(
                next.array->items[FUT_AUX], -1);
        }
        (*head)++;
        freya_value_release(next);
        progressed = 1;
    }
    if (*head == *count) {
        *head = 0;
        *count = 0;
    } else if (*head >= 1024 && *head * 2 >= *count) {
        /* Remaining is at most the popped prefix, so copying it
           charges O(1) amortized to each completed waiter. */
        size_t remaining = *count - *head;
        memmove(items, items + *head, remaining * sizeof *items);
        *head = 0;
        *count = remaining;
    }
    return progressed;
}

static int recheck_channel_waiters(FreyaVm *vm, FreyaSpan span) {
    int progressed = 0;
    int pass_progressed = 1;
    /* A completed sender can ready a receiver and the reverse,
       so repeat until a full pass completes nothing. Every
       progressing pass consumes at least one waiter. */
    while (pass_progressed && !vm->exited) {
        size_t i;
        pass_progressed = 0;
        for (i = 0; i < vm->channel_waiter_count; i++) {
            FreyaChannelWaiters *waiters =
                &vm->channel_waiters[i];
            if (recheck_waiter_queue(vm, waiters->channel,
                                     waiters->receivers,
                                     &waiters->recv_head,
                                     &waiters->recv_count, span)) {
                pass_progressed = 1;
            }
            if (recheck_waiter_queue(vm, waiters->channel,
                                     waiters->senders,
                                     &waiters->send_head,
                                     &waiters->send_count, span)) {
                pass_progressed = 1;
            }
        }
        if (pass_progressed) {
            progressed = 1;
        }
    }
    return progressed;
}

static int has_channel_waiters(FreyaVm *vm) {
    size_t i;
    for (i = 0; i < vm->channel_waiter_count; i++) {
        FreyaChannelWaiters *waiters = &vm->channel_waiters[i];
        if (waiters->send_head < waiters->send_count ||
            waiters->recv_head < waiters->recv_count) {
            return 1;
        }
    }
    return 0;
}

/* VM finish: releases waiter futures still queued,
   removing each one's channel interest and async-receive
   count first, so a channel shared with other threads
   carries no stale interest from a dead VM. */
void freya_vm_channel_waiters_clear(FreyaVm *vm) {
    size_t w;
    for (w = 0; w < vm->channel_waiter_count; w++) {
        FreyaChannelWaiters *waiters = &vm->channel_waiters[w];
        size_t q;
        for (q = waiters->send_head; q < waiters->send_count;
             q++) {
            freya_vm_channel_interest_remove(waiters->channel,
                                             vm->reactor);
            freya_value_release(waiters->senders[q]);
        }
        for (q = waiters->recv_head; q < waiters->recv_count;
             q++) {
            FreyaValue next = waiters->receivers[q];
            freya_vm_channel_interest_remove(waiters->channel,
                                             vm->reactor);
            freya_vm_channel_async_recv_interest(
                next.array->items[FUT_AUX], -1);
            freya_value_release(next);
        }
        waiters->send_head = waiters->send_count;
        waiters->recv_head = waiters->recv_count;
    }
}

static FreyaValue block_on_inner(FreyaVm *vm, FreyaValue future,
                                 FreyaSpan span) {
    if (freya_vm_reactor_ensure(vm) == NULL) {
        freya_value_release(future);
        freya_vm_runtime_error(
            vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
            "could not create the asynchronous reactor");
        return freya_value_void();
    }
    freya_vm_future_enqueue(vm, future);
    while (!freya_vm_future_is_done(future) && !vm->exited) {
        int progressed = 0;
        /* One turn polls the futures queued at its start.
           Futures enqueued during the turn (woken waiters,
           still-waiting primitives) run next turn, so a
           not-ready primitive cannot spin the loop. */
        size_t turn_end = vm->run_queue_count;
        while (vm->run_queue_head < turn_end && !vm->exited) {
            FreyaValue next = vm->run_queue[vm->run_queue_head++];
            int64_t primitive;
            int requeue = 0;
            next.array->items[FUT_QUEUED] = freya_value_integer(0);
            channel_run_queued(vm, next, -1);
            primitive =
                next.array->items[FUT_PRIMITIVE].integer_value;
            if (!freya_vm_future_is_done(next) &&
                (fut_state(next) != FUT_WAITING ||
                 primitive != PRIM_FRAME)) {
                int polled = poll_future(vm, next, span);
                if (polled > 0) {
                    progressed = 1;
                } else if (polled < 0) {
                    requeue = 1;
                }
            }
            if (requeue) {
                void *channel = primitive_channel(next);
                if (primitive == PRIM_TIMER ||
                    primitive == PRIM_TASK_GROUP_JOIN) {
                    /* The armed uv_timer glue holds the future
                       and enqueues it at the deadline; a group
                       join is held by its waiter registration
                       on each pending child and enqueued when
                       one settles. The queue reference ends
                       here either way, so neither spins the
                       loop nor masks a deadlock. */
                    freya_value_release(next);
                } else if (channel != NULL) {
                    /* Wait in the channel queue, not the run
                       queue; only its head is rechecked. */
                    channel_waiter_push(vm, next, channel,
                                        primitive);
                } else {
                    /* Move the queue reference to the next
                       turn; retain/release would buffer the
                       future as a possible cycle root on every
                       turn. */
                    future_enqueue_owned(vm, next);
                }
            } else {
                freya_value_release(next);
            }
            if (freya_vm_future_is_done(future)) {
                break;
            }
        }
        if (!freya_vm_future_is_done(future) && !vm->exited &&
            recheck_channel_waiters(vm, span)) {
            progressed = 1;
        }
        if (vm->run_queue_head == vm->run_queue_count) {
            vm->run_queue_head = 0;
            vm->run_queue_count = 0;
        } else if (vm->run_queue_head >= 1024 &&
                   vm->run_queue_head * 2 >= vm->run_queue_count) {
            /* Compact when the consumed prefix dominates, so
               the queue array does not grow without bound over
               a long block_on_task. */
            size_t remaining =
                vm->run_queue_count - vm->run_queue_head;
            memmove(vm->run_queue,
                    vm->run_queue + vm->run_queue_head,
                    remaining * sizeof *vm->run_queue);
            vm->run_queue_head = 0;
            vm->run_queue_count = remaining;
        }
        if (freya_vm_future_is_done(future) || vm->exited) {
            break;
        }
        if (progressed) {
            /* Runnable work ran this turn: collect any timer
               or async callbacks already ready without
               parking, then take the next turn. Callbacks
               only enqueue futures, so this cannot run
               Freya code or swallow a spawned task. With no
               pending io the run could only deliver the
               no-op async wake, and channel readiness is
               rechecked synchronously above, so skip the
               epoll syscall entirely. */
            if (freya_vm_reactor_needs_nowait(vm)) {
                freya_vm_reactor_run_nowait(vm);
            }
            continue;
        }
        {
            /* Nothing progressed. Futures enqueued during the
               turn that this turn did not poll (woken frames,
               spawns, unpolled primitives) are runnable next
               turn; requeued select, file, HTTPS, and TCP
               primitives are waiting on readiness, not
               runnable. */
            int runnable = 0;
            int has_readiness = 0;
            size_t i;
            for (i = vm->run_queue_head; i < vm->run_queue_count;
                 i++) {
                int64_t primitive =
                    vm->run_queue[i]
                        .array->items[FUT_PRIMITIVE]
                        .integer_value;
                if (primitive == PRIM_FRAME ||
                    primitive == PRIM_YIELD ||
                    primitive == PRIM_TIMER ||
                    primitive == PRIM_CHANNEL_RECV ||
                    primitive == PRIM_CHANNEL_SEND) {
                    runnable = 1;
                } else {
                    /* Select, file, HTTPS, and TCP
                       primitives wait on channel interest,
                       a deadline timer, queued-work
                       completion, or socket readiness. */
                    has_readiness = 1;
                }
            }
            if (runnable) {
                if (freya_vm_reactor_needs_nowait(vm)) {
                    freya_vm_reactor_run_nowait(vm);
                }
                continue;
            }
            /* A wait cycle with no readiness source is a
               deadlock and is reported, never spun on.
               Readiness is a channel waiter (a counterpart
               may act from another thread), pending io (an
               armed timer, unobserved queued work, an
               armed tcp wait, or an in-flight https
               transfer), or a waiting primitive
               above. */
            if (has_channel_waiters(vm) ||
                freya_vm_reactor_pending_io(vm) > 0) {
                has_readiness = 1;
            }
            if (!has_readiness) {
                /* Walk the wait chain from the root: a cycle or a
                   pending frame nobody enqueued is a deadlock. */
                FreyaValue at = future;
                size_t hops;
                int cycle = 0;
                for (hops = 0; hops < 1024; hops++) {
                    FreyaValue waiting =
                        at.array->items[FUT_WAITING_ON];
                    if (waiting.kind != FREYA_TYPE_FUTURE &&
                        waiting.kind != FREYA_TYPE_TASK) {
                        break;
                    }
                    if (waiting.array == future.array) {
                        cycle = 1;
                        break;
                    }
                    at = waiting;
                }
                (void)cycle;
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_CONCURRENCY,
                    "asynchronous deadlock: the future waits on a task "
                    "that can never run (a wait cycle, or a future "
                    "nobody spawned or awaited)");
                freya_value_release(future);
                return freya_value_void();
            }
            /* Park in the reactor until a timer fires or a
               registered channel wakes this VM, or queued work
               completes.
               UV_RUN_ONCE, never UV_RUN_DEFAULT: one batch of
               callbacks, then the scheduler takes its turn
               and rechecks deadlock and spawned-task drop.
               A wakeup that arrived during the turn leaves
               the async handle pending, so this returns at
               once instead of losing it. */
            freya_vm_reactor_run_once(vm);
        }
    }
    if (vm->exited) {
        freya_vm_task_observe(future);
        freya_value_release(future);
        return freya_value_void();
    }
    if (fut_state(future) == FUT_READY) {
        FreyaValue result =
            freya_value_retain(future.array->items[FUT_RESULT]);
        freya_vm_task_observe(future);
        freya_value_release(future);
        return result;
    }
    {
        char message[512];
        FreyaValue error = future.array->items[FUT_RESULT];
        if (error.kind == FREYA_TYPE_STRING) {
            size_t length = error.string->length;
            if (length >= sizeof message) {
                length = sizeof message - 1;
            }
            memcpy(message, error.string->data, length);
            message[length] = '\0';
        } else {
            snprintf(message, sizeof message, "task cancelled");
        }
        freya_vm_task_observe(future);
        freya_value_release(future);
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_CONCURRENCY, message);
        return freya_value_void();
    }
}

/* Outermost block_on_task exit settles still-pending spawned
   tasks; no background executor keeps them alive for a later
   block_on_task. A detached task is cancelled and its
   cleanup failure or exit is suppressed under the
   block_on_task outcome, because detach_task or
   detach_group was written. A pending owned or group-owned
   task is a runtime error naming the pending task: it is
   cancelled, its deferred cleanup runs, and a cleanup
   failure chains into the error instead of being
   suppressed. A failed owned task nobody observed is an
   error the same way; a detached failure is suppressed,
   and a group failure belongs to the join. */
FreyaValue freya_vm_block_on(FreyaVm *vm, FreyaValue future,
                             FreyaSpan span) {
    FreyaValue result;
    size_t i;
    char boundary_error[1024];
    int have_boundary_error = 0;
    boundary_error[0] = '\0';
    vm->block_on_depth++;
    result = block_on_inner(vm, future, span);
    vm->block_on_depth--;
    if (vm->block_on_depth > 0) {
        return result;
    }
    for (i = 0; i < vm->spawned_count; i++) {
        FreyaValue task = vm->spawned[i];
        int64_t ownership = fut_ownership(task);
        if (!freya_vm_future_is_done(task)) {
            int detached = ownership == OWN_DETACHED;
            int had_exited = vm->exited;
            int had_exit_code = vm->exit_code;
            task.array->items[FUT_CANCEL] = freya_value_integer(1);
            if (fut_state(task) == FUT_WAITING) {
                fut_set_state(task, FUT_PENDING);
            }
            poll_future(vm, task, span);
            if (detached) {
                /* Suppression is the written detach: a
                   cleanup failure already travelled into the
                   task future, which nobody observes, and a
                   cleanup exit does not replace the
                   block_on_task outcome. */
                if (!had_exited && vm->exited) {
                    vm->exited = 0;
                    vm->failed = 0;
                    vm->exit_code = had_exit_code;
                }
            } else if (!have_boundary_error) {
                have_boundary_error = 1;
                if (fut_state(task) == FUT_FAILED &&
                    task.array->items[FUT_RESULT].kind ==
                        FREYA_TYPE_STRING &&
                    strcmp(task.array->items[FUT_RESULT]
                               .string->data,
                           "task cancelled") != 0) {
                    snprintf(
                        boundary_error, sizeof boundary_error,
                        "pending %s task at block_on_task "
                        "return was cancelled and its cleanup "
                        "failed: %s",
                        ownership == OWN_GROUP ? "task-group"
                                               : "owned",
                        task.array->items[FUT_RESULT].string->data);
                } else {
                    snprintf(
                        boundary_error, sizeof boundary_error,
                        "pending %s task at block_on_task "
                        "return: await it, join its task "
                        "group, or detach it explicitly",
                        ownership == OWN_GROUP ? "task-group"
                                               : "owned");
                }
            }
        } else if ((fut_state(task) == FUT_FAILED ||
                    fut_state(task) == FUT_CANCELLED) &&
                   ownership == OWN_OWNED &&
                   !have_boundary_error) {
            FreyaValue error = task.array->items[FUT_RESULT];
            have_boundary_error = 1;
            snprintf(boundary_error, sizeof boundary_error,
                     "spawned task failed and nobody observed "
                     "it: %s",
                     error.kind == FREYA_TYPE_STRING
                         ? error.string->data
                         : "task cancelled");
        }
        freya_value_release(task);
    }
    vm->spawned_count = 0;
    /* Run closing callbacks for timers cancelled by the drop
       now, so their futures release promptly instead of at
       the next block_on_task or VM destroy. */
    freya_vm_reactor_run_nowait(vm);
    freya_vm_drain_finalizers(vm);
    if (have_boundary_error && !vm->exited) {
        freya_value_release(result);
        if (vm->failed) {
            /* The root outcome already failed; chain the
               boundary error as a second diagnostic rather
               than suppressing either. */
            vm->failed = 0;
            freya_vm_runtime_error(vm, span,
                                   FREYA_DIAG_RUNTIME_CONCURRENCY,
                                   boundary_error);
        } else {
            freya_vm_runtime_error(vm, span,
                                   FREYA_DIAG_RUNTIME_CONCURRENCY,
                                   boundary_error);
        }
        return freya_value_void();
    }
    return result;
}
