#define _POSIX_C_SOURCE 200809L

#include "net/net_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ws2tcpip.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

/* TCP handles and the raw socket helpers shared with the
 * HTTP client in http.c.
 *
 * Sockets are small integer handles into a process table;
 * closing twice is a no-op and a stale handle is an Err, never
 * a crash. The table is process-wide (not per VM) because a
 * handle is just an integer in Freya code and may be passed between
 * VMs, including VMs on other threads: the canonical server
 * shape binds a listener, accepts on a spawned thread, and
 * connects from the main thread, so table operations are
 * synchronized and distinct handles may be created, used, and
 * closed concurrently. The lock is never held across a blocking
 * socket call. Closing a handle concurrently with an operation
 * on that same handle remains the caller's synchronization,
 * exactly as with close(2) against a concurrent read(2). */

#define FREYA_SOCKET_TIMEOUT_MS 30000


/* Name resolution and connection establishment: bounded
 * getaddrinfo on a helper thread, numeric literals parsed
 * locally, and connect with the remaining budget. The
 * socket table and TCP handle API live in net.c. */

/* ---------------------------------------------------------------- */
/* Deadline-bounded name resolution                                 */

/* getaddrinfo has no deadline parameter, and an unresponsive
   resolver otherwise holds a request past every timeout the
   caller named. Resolution therefore runs on a helper thread
   and the caller waits only until its deadline, the same
   threaded-resolver shape curl uses. On timeout the helper is
   abandoned: it finishes whenever the system resolver returns
   and frees its own result, so no caller state is touched
   after the deadline. The number of resolutions in flight is
   capped, so a caller looping on tiny timeouts against a dead
   resolver cannot spawn threads without bound; past the cap
   resolution fails immediately instead of queueing. Numeric
   literals never reach the helper: they are parsed locally
   with AI_NUMERICHOST and cannot touch the network. */

#define FREYA_RESOLVE_IN_FLIGHT_LIMIT 128

static FreyaResolveFn resolve_override;

void freya_net_set_resolver(FreyaResolveFn resolver) {
    resolve_override = resolver;
}

static int resolve_call(const char *host, const char *service,
                        const struct addrinfo *hints,
                        struct addrinfo **out) {
    if (resolve_override != NULL) {
        return resolve_override(host, service, hints, out);
    }
    return getaddrinfo(host, service, hints, out);
}

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#endif
#if defined(_WIN32)
typedef SRWLOCK ResolveLock;
#define RESOLVE_LOCK_INIT SRWLOCK_INIT
static void resolve_lock(ResolveLock *lock) {
    AcquireSRWLockExclusive(lock);
}
static void resolve_unlock(ResolveLock *lock) {
    ReleaseSRWLockExclusive(lock);
}
#else
typedef pthread_mutex_t ResolveLock;
#define RESOLVE_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static void resolve_lock(ResolveLock *lock) {
    pthread_mutex_lock(lock);
}
static void resolve_unlock(ResolveLock *lock) {
    pthread_mutex_unlock(lock);
}
#endif

static ResolveLock resolve_in_flight_lock = RESOLVE_LOCK_INIT;
static int resolve_in_flight;

static int resolve_acquire_slot(void) {
    int acquired = 0;
    resolve_lock(&resolve_in_flight_lock);
    if (resolve_in_flight < FREYA_RESOLVE_IN_FLIGHT_LIMIT) {
        resolve_in_flight++;
        acquired = 1;
    }
    resolve_unlock(&resolve_in_flight_lock);
    return acquired;
}

static void resolve_release_slot(void) {
    resolve_lock(&resolve_in_flight_lock);
    resolve_in_flight--;
    resolve_unlock(&resolve_in_flight_lock);
}

typedef struct {
    char *host;
    char *service; /* NULL when the caller named no port */
    struct addrinfo hints;
    struct addrinfo *result;
    int gai_error;
    int done;
    int abandoned;
    int refs; /* caller and helper, under lock */
    ResolveLock lock;
#if defined(_WIN32)
    CONDITION_VARIABLE ready;
#else
    pthread_cond_t ready;
#endif
} ResolveJob;

static void resolve_job_free(ResolveJob *job) {
    free(job->host);
    free(job->service);
#if !defined(_WIN32)
    pthread_cond_destroy(&job->ready);
    pthread_mutex_destroy(&job->lock);
#endif
    free(job);
}

/* Drops one reference; the last drop frees the job. The result
   is owned by whoever took it out under the lock, never by
   the job at free time. */
static void resolve_job_drop(ResolveJob *job) {
    int last;
    resolve_lock(&job->lock);
    last = --job->refs == 0;
    resolve_unlock(&job->lock);
    if (last) {
        resolve_job_free(job);
    }
}

static void resolve_job_run(ResolveJob *job) {
    struct addrinfo *result = NULL;
    int gai_error = resolve_call(job->host, job->service,
                                 &job->hints, &result);
    resolve_lock(&job->lock);
    job->gai_error = gai_error;
    job->done = 1;
    if (job->abandoned) {
        /* The caller already returned at its deadline; the
           result is ours to free. */
        if (result != NULL) {
            freeaddrinfo(result);
        }
    } else {
        job->result = result;
    }
#if defined(_WIN32)
    WakeConditionVariable(&job->ready);
#else
    pthread_cond_signal(&job->ready);
#endif
    resolve_unlock(&job->lock);
    resolve_release_slot();
    resolve_job_drop(job);
}

#if defined(_WIN32)
static DWORD WINAPI resolve_thread(void *context) {
    resolve_job_run((ResolveJob *)context);
    return 0;
}
#else
static void *resolve_thread(void *context) {
    resolve_job_run((ResolveJob *)context);
    return NULL;
}
#endif

static int host_is_numeric_literal(const char *host) {
    unsigned char bytes[16];
#if defined(_WIN32)
    return InetPtonA(AF_INET, host, bytes) == 1 ||
           InetPtonA(AF_INET6, host, bytes) == 1;
#else
    return inet_pton(AF_INET, host, bytes) == 1 ||
           inet_pton(AF_INET6, host, bytes) == 1;
#endif
}

static char *resolve_dup(const char *text) {
    size_t length;
    char *copy;
    if (text == NULL) {
        return NULL;
    }
    length = strlen(text) + 1;
    copy = (char *)malloc(length);
    if (copy != NULL) {
        memcpy(copy, text, length);
    }
    return copy;
}

/* Resolves host/service, waiting no later than deadline_ms
   (freya_net_now_ms scale). On success returns 1 with a
   freeaddrinfo-owned result. On failure returns 0 with a
   static message; *timed_out_out is 1 when the deadline
   expired during resolution and 0 otherwise, and the caller
   names which budget the deadline was. */
static int resolve_bounded(const char *host, const char *service,
                           int64_t deadline_ms,
                           struct addrinfo **out,
                           const char **error_out,
                           int *timed_out_out) {
    struct addrinfo hints;
    ResolveJob *job;
    int64_t wait_ms;
    *out = NULL;
    *timed_out_out = 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (host_is_numeric_literal(host)) {
        int gai_error;
        hints.ai_flags = AI_NUMERICHOST;
        gai_error = resolve_call(host, service, &hints, out);
        if (gai_error != 0) {
            *error_out = freya_net_error_format(
                "cannot resolve host '%s': %s", host,
                gai_strerror(gai_error));
            return 0;
        }
        return 1;
    }
    if (deadline_ms <= freya_net_now_ms()) {
        *timed_out_out = 1;
        *error_out = "dns resolution timeout exceeded";
        return 0;
    }
    if (!resolve_acquire_slot()) {
        *error_out = "too many name resolutions in flight";
        return 0;
    }
    job = (ResolveJob *)calloc(1, sizeof *job);
    if (job == NULL) {
        resolve_release_slot();
        *error_out = "out of memory";
        return 0;
    }
    job->host = resolve_dup(host);
    job->service = resolve_dup(service);
    job->hints = hints;
    job->refs = 2; /* caller and helper */
#if defined(_WIN32)
    InitializeSRWLock(&job->lock);
    InitializeConditionVariable(&job->ready);
#else
    pthread_mutex_init(&job->lock, NULL);
#if defined(__APPLE__)
    /* macOS has no pthread_condattr_setclock: the condition
       variable waits on CLOCK_REALTIME there, and the wait
       below converts the remaining budget onto that clock. */
    pthread_cond_init(&job->ready, NULL);
#else
    {
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        pthread_cond_init(&job->ready, &attr);
        pthread_condattr_destroy(&attr);
    }
#endif
#endif
    if (job->host == NULL ||
        (service != NULL && job->service == NULL)) {
        job->refs = 1;
        resolve_job_drop(job);
        resolve_release_slot();
        *error_out = "out of memory";
        return 0;
    }
    {
        int started;
#if defined(_WIN32)
        HANDLE thread = CreateThread(NULL, 0, resolve_thread,
                                     job, 0, NULL);
        started = thread != NULL;
        if (started) {
            CloseHandle(thread);
        }
#else
        pthread_t thread;
        started = pthread_create(&thread, NULL, resolve_thread,
                                 job) == 0;
        if (started) {
            pthread_detach(thread);
        }
#endif
        if (!started) {
            /* Fail closed: running getaddrinfo inline would
               silently drop the deadline the caller named. */
            job->refs = 1;
            resolve_job_drop(job);
            resolve_release_slot();
            *error_out = freya_net_error_format(
                "cannot resolve host '%s': cannot start the "
                "resolver thread",
                host);
            return 0;
        }
    }
    resolve_lock(&job->lock);
    while (!job->done) {
        wait_ms = deadline_ms - freya_net_now_ms();
        if (wait_ms <= 0) {
            break;
        }
#if defined(_WIN32)
        if (!SleepConditionVariableSRW(
                &job->ready, &job->lock,
                wait_ms > 3600000 ? 3600000 : (DWORD)wait_ms,
                0)) {
            break; /* timeout or error: recheck done below */
        }
#else
        {
            struct timespec until;
#if defined(__APPLE__)
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += (time_t)(wait_ms / 1000);
            until.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
            if (until.tv_nsec >= 1000000000L) {
                until.tv_sec += 1;
                until.tv_nsec -= 1000000000L;
            }
#else
            until.tv_sec = (time_t)(deadline_ms / 1000);
            until.tv_nsec =
                (long)(deadline_ms % 1000) * 1000000L;
#endif
            if (pthread_cond_timedwait(&job->ready, &job->lock,
                                       &until) != 0) {
                break;
            }
        }
#endif
    }
    if (!job->done) {
        job->abandoned = 1;
        resolve_unlock(&job->lock);
        resolve_job_drop(job);
        *timed_out_out = 1;
        *error_out = "dns resolution timeout exceeded";
        return 0;
    }
    *out = job->result;
    job->result = NULL;
    {
        int gai_error = job->gai_error;
        resolve_unlock(&job->lock);
        resolve_job_drop(job);
        if (gai_error != 0 || *out == NULL) {
            if (*out != NULL) {
                freeaddrinfo(*out);
                *out = NULL;
            }
            *error_out = gai_error != 0
                             ? freya_net_error_format(
                                   "cannot resolve host '%s': %s",
                                   host, gai_strerror(gai_error))
                             : freya_net_error_format(
                                   "cannot resolve host '%s': "
                                   "no addresses returned",
                                   host);
            return 0;
        }
    }
    return 1;
}

FreyaSocket freya_net_connect_timeout(const char *host, int port,
                                      int64_t connect_timeout_ms,
                                      int64_t deadline_ms,
                                      const char **error_out,
                                      int *timed_out_out) {
    char port_text[16];
    struct addrinfo *addresses = NULL;
    struct addrinfo *at;
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    int64_t connect_deadline =
        freya_net_now_ms() + connect_timeout_ms;
    int64_t resolve_deadline = connect_deadline;
    int resolve_total_first = 0;
    int resolve_timed_out = 0;
    int last_os_code = 0;
    *timed_out_out = 0;
    if (!freya_net_init()) {
        *error_out = "cannot initialize networking";
        return FREYA_INVALID_SOCKET;
    }
    snprintf(port_text, sizeof port_text, "%d", port);
    if (deadline_ms > 0 && deadline_ms < resolve_deadline) {
        resolve_deadline = deadline_ms;
        resolve_total_first = 1;
    }
    if (!resolve_bounded(host, port_text, resolve_deadline,
                         &addresses, error_out,
                         &resolve_timed_out)) {
        if (resolve_timed_out) {
            *timed_out_out = resolve_total_first ? 2 : 1;
            if (resolve_total_first) {
                *error_out = "total timeout exceeded";
            }
        }
        return FREYA_INVALID_SOCKET;
    }
    for (at = addresses; at != NULL; at = at->ai_next) {
        int64_t now = freya_net_now_ms();
        int64_t wait = connect_deadline - now;
        int total_first = 0;
        int connected;
        if (deadline_ms > 0 && deadline_ms - now < wait) {
            wait = deadline_ms - now;
            total_first = 1;
        }
        if (wait <= 0) {
            *timed_out_out =
                total_first ||
                        (deadline_ms > 0 && deadline_ms <= now)
                    ? 2
                    : 1;
            break;
        }
        sock = socket(at->ai_family, at->ai_socktype, at->ai_protocol);
        if (sock == FREYA_INVALID_SOCKET) {
            last_os_code = freya_net_last_os_code();
            continue;
        }
        if (!freya_net_set_nonblocking(sock, 1)) {
            last_os_code = freya_net_last_os_code();
            freya_net_close(sock);
            sock = FREYA_INVALID_SOCKET;
            continue;
        }
        if (connect(sock, at->ai_addr, (int)at->ai_addrlen) == 0) {
            connected = 1;
        }
#if defined(_WIN32)
        else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            connected = freya_net_wait_connected(sock, wait);
        }
#else
        else if (errno == EINPROGRESS) {
            connected = freya_net_wait_connected(sock, wait);
        }
#endif
        else {
            connected = 0;
        }
        if (connected == 0) {
            last_os_code = freya_net_last_os_code();
        }
        if (connected == 1 &&
            freya_net_set_nonblocking(sock, 0)) {
            break;
        }
        if (connected == 1) {
            last_os_code = freya_net_last_os_code();
        }
        freya_net_close(sock);
        sock = FREYA_INVALID_SOCKET;
        if (connected < 0) {
            *timed_out_out = total_first ? 2 : 1;
            break;
        }
    }
    freeaddrinfo(addresses);
    if (sock == FREYA_INVALID_SOCKET) {
        /* The timeout texts are documented exact strings
           (docs/stdlib/https.md); the refusal path names the
           target and the OS reason. */
        *error_out =
            *timed_out_out == 2
                ? "total timeout exceeded"
                : *timed_out_out == 1
                      ? "connect timeout exceeded"
                      : last_os_code != 0
                            ? freya_net_error_format(
                                  "connect to %s:%d failed: %s",
                                  host, port,
                                  freya_net_os_error_text(
                                      last_os_code))
                            : freya_net_error_format(
                                  "connect to %s:%d failed",
                                  host, port);
    }
    return sock;
}

FreyaSocket freya_net_connect(const char *host, int port,
                              const char **error_out) {
    int timed_out = 0;
    FreyaSocket sock = freya_net_connect_timeout(
        host, port, FREYA_SOCKET_TIMEOUT_MS, 0, error_out,
        &timed_out);
    if (sock != FREYA_INVALID_SOCKET) {
        freya_net_set_timeouts(sock, FREYA_SOCKET_TIMEOUT_MS);
    }
    return sock;
}

int freya_net_resolve_timeout(const char *host,
                              unsigned char addr[16],
                              int *is_ipv6,
                              int64_t connect_timeout_ms,
                              int64_t deadline_ms,
                              const char **error_out,
                              int *timed_out_out) {
    struct addrinfo *addresses = NULL;
    struct addrinfo *at;
    int64_t resolve_deadline =
        freya_net_now_ms() + connect_timeout_ms;
    int total_first = 0;
    int resolve_timed_out = 0;
    *timed_out_out = 0;
    if (!freya_net_init()) {
        *error_out = "cannot initialize networking";
        return 0;
    }
    if (deadline_ms > 0 && deadline_ms < resolve_deadline) {
        resolve_deadline = deadline_ms;
        total_first = 1;
    }
    if (!resolve_bounded(host, NULL, resolve_deadline,
                         &addresses, error_out,
                         &resolve_timed_out)) {
        if (resolve_timed_out) {
            *timed_out_out = total_first ? 2 : 1;
            if (total_first) {
                *error_out = "total timeout exceeded";
            }
        }
        return 0;
    }
    /* One address crosses to the SOCKS proxy, so there is no
       happy-eyeballs fallback if it refuses: prefer IPv4,
       which dual-stack services almost always listen on,
       over an IPv6 address that may not be served. */
    for (at = addresses; at != NULL; at = at->ai_next) {
        if (at->ai_family == AF_INET) {
            const struct sockaddr_in *in =
                (const struct sockaddr_in *)at->ai_addr;
            memcpy(addr, &in->sin_addr, 4);
            *is_ipv6 = 0;
            freeaddrinfo(addresses);
            return 1;
        }
    }
    for (at = addresses; at != NULL; at = at->ai_next) {
        if (at->ai_family == AF_INET6) {
            const struct sockaddr_in6 *in6 =
                (const struct sockaddr_in6 *)at->ai_addr;
            memcpy(addr, &in6->sin6_addr, 16);
            *is_ipv6 = 1;
            freeaddrinfo(addresses);
            return 1;
        }
    }
    freeaddrinfo(addresses);
    *error_out = freya_net_error_format(
        "cannot resolve host '%s': no IPv4 or IPv6 address "
        "returned",
        host);
    return 0;
}

