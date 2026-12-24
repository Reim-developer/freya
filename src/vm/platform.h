#ifndef FREYA_VM_PLATFORM_H
#define FREYA_VM_PLATFORM_H

/* Portable thread, mutex, and condition-variable surface for
   the VM runtime: pthreads on POSIX, Win32 on Windows. This is
   the one place the runtime names OS synchronization types, so
   async, thread, channel, and FFI code stays platform-free.
   Invariant: every function here either succeeds or the caller
   treats the failure as a runtime error; none of them exit the
   process. */

#define _POSIX_C_SOURCE 200809L
#include <stddef.h>
#include <time.h>
#include <stdint.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HANDLE FreyaThread;
typedef CRITICAL_SECTION FreyaMutex;
typedef CONDITION_VARIABLE FreyaCond;
#else
#include <pthread.h>
typedef pthread_t FreyaThread;
typedef pthread_mutex_t FreyaMutex;
typedef pthread_cond_t FreyaCond;
#endif

typedef void *(*FreyaThreadFn)(void *argument);

/* Returns 1 when the thread started. The stack size is explicit
   so deep Freya recursion in a worker has the same headroom as
   the main thread. On Windows the 8 MiB is a reservation, not
   the initial commit: without STACK_SIZE_PARAM_IS_A_RESERVATION
   CreateThread commits the full stack per thread, so a burst of
   64 connection or async-pool threads committed 512 MiB and
   thread creation thrashed or failed under memory pressure,
   resetting the connections those threads were to serve. Pages
   commit on demand as the stack grows into the reservation. */
static inline int freya_thread_start(FreyaThread *thread,
                                     FreyaThreadFn fn, void *argument) {
#if defined(_WIN32)
    *thread = CreateThread(NULL, 8u * 1024u * 1024u,
                           (LPTHREAD_START_ROUTINE)fn, argument,
                           STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    return *thread != NULL;
#else
    pthread_attr_t attr;
    int ok;
    if (pthread_attr_init(&attr) != 0) {
        return 0;
    }
    pthread_attr_setstacksize(&attr, 8u * 1024u * 1024u);
    ok = pthread_create(thread, &attr, fn, argument) == 0;
    pthread_attr_destroy(&attr);
    return ok;
#endif
}

static inline void freya_thread_join(FreyaThread thread) {
#if defined(_WIN32)
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
}

static inline void freya_mutex_init(FreyaMutex *mutex) {
#if defined(_WIN32)
    InitializeCriticalSection(mutex);
#else
    pthread_mutex_init(mutex, NULL);
#endif
}
static inline void freya_mutex_lock(FreyaMutex *mutex) {
#if defined(_WIN32)
    EnterCriticalSection(mutex);
#else
    pthread_mutex_lock(mutex);
#endif
}
static inline void freya_mutex_unlock(FreyaMutex *mutex) {
#if defined(_WIN32)
    LeaveCriticalSection(mutex);
#else
    pthread_mutex_unlock(mutex);
#endif
}
static inline void freya_mutex_destroy(FreyaMutex *mutex) {
#if defined(_WIN32)
    DeleteCriticalSection(mutex);
#else
    pthread_mutex_destroy(mutex);
#endif
}

static inline void freya_cond_init(FreyaCond *cond) {
#if defined(_WIN32)
    InitializeConditionVariable(cond);
#else
    pthread_cond_init(cond, NULL);
#endif
}
static inline void freya_cond_wait(FreyaCond *cond, FreyaMutex *mutex) {
#if defined(_WIN32)
    SleepConditionVariableCS(cond, mutex, INFINITE);
#else
    pthread_cond_wait(cond, mutex);
#endif
}
/* Timed wait: timeout_ms from now; spurious wakeups are
   possible and callers recheck their condition. */
static inline void freya_cond_timedwait_ms(FreyaCond *cond,
                                           FreyaMutex *mutex,
                                           int64_t timeout_ms) {
#if defined(_WIN32)
    SleepConditionVariableCS(
        cond, mutex,
        timeout_ms > 3600000 ? 3600000 : (DWORD)timeout_ms);
#else
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += (time_t)(timeout_ms / 1000);
    deadline.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(cond, mutex, &deadline);
#endif
}
static inline void freya_cond_signal(FreyaCond *cond) {
#if defined(_WIN32)
    WakeConditionVariable(cond);
#else
    pthread_cond_signal(cond);
#endif
}
static inline void freya_cond_broadcast(FreyaCond *cond) {
#if defined(_WIN32)
    WakeAllConditionVariable(cond);
#else
    pthread_cond_broadcast(cond);
#endif
}
static inline void freya_cond_destroy(FreyaCond *cond) {
#if defined(_WIN32)
    (void)cond;
#else
    pthread_cond_destroy(cond);
#endif
}

/* Monotonic milliseconds for async timers. */
static inline int64_t freya_now_ms(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

static inline void freya_sleep_ms(int64_t ms) {
#if defined(_WIN32)
    Sleep(ms > 3600000 ? 3600000 : (DWORD)ms);
#else
    struct timespec request;
    request.tv_sec = (time_t)(ms / 1000);
    request.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&request, &request) != 0) {
    }
#endif
}


#endif
