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
 * handle is just an int in Freya code and may be passed between
 * VMs, including VMs on other threads: the canonical server
 * shape binds a listener, accepts on a spawned thread, and
 * connects from the main thread, so table operations are
 * synchronized and distinct handles may be created, used, and
 * closed concurrently. The lock is never held across a blocking
 * socket call. Closing a handle concurrently with an operation
 * on that same handle remains the caller's synchronization,
 * exactly as with close(2) against a concurrent read(2). */

#define FREYA_SOCKET_TABLE_SIZE 64
#define FREYA_SOCKET_TIMEOUT_MS 30000

#if defined(_WIN32)
typedef SRWLOCK NetLock;
#define NET_LOCK_INIT SRWLOCK_INIT
static void net_lock(NetLock *lock) {
    AcquireSRWLockExclusive(lock);
}
static void net_unlock(NetLock *lock) {
    ReleaseSRWLockExclusive(lock);
}
#else
typedef pthread_mutex_t NetLock;
#define NET_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static void net_lock(NetLock *lock) {
    pthread_mutex_lock(lock);
}
static void net_unlock(NetLock *lock) {
    pthread_mutex_unlock(lock);
}
#endif

static NetLock socket_table_lock = NET_LOCK_INIT;
static FreyaSocket socket_table[FREYA_SOCKET_TABLE_SIZE];
static int socket_table_ready;

void freya_net_close(FreyaSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

int freya_net_init(void) {
    static NetLock init_lock = NET_LOCK_INIT;
    static int started;
    int ok = 1;
    net_lock(&init_lock);
    if (!started) {
#if defined(_WIN32)
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            ok = 0;
        } else {
            started = 1;
        }
#else
        /* A peer that aborts mid-handshake or mid-write must
           surface as an Err, not kill the process with
           SIGPIPE. */
        signal(SIGPIPE, SIG_IGN);
        started = 1;
#endif
    }
    net_unlock(&init_lock);
    return ok;
}

/* Caller holds socket_table_lock. */
static void socket_table_init_locked(void) {
    size_t i;
    if (socket_table_ready) {
        return;
    }
    for (i = 0; i < FREYA_SOCKET_TABLE_SIZE; i++) {
        socket_table[i] = FREYA_INVALID_SOCKET;
    }
    socket_table_ready = 1;
}

/* Stores sock and returns its 1-based handle, or 0 when the
   table is full. On 0 the caller still owns sock. The scan and
   the claim are one critical section: an accept on one thread
   racing a connect on another must never hand both callers the
   same handle for two different sockets. */
static int socket_store(FreyaSocket sock) {
    size_t i;
    int handle = 0;
    net_lock(&socket_table_lock);
    socket_table_init_locked();
    for (i = 0; i < FREYA_SOCKET_TABLE_SIZE; i++) {
        if (socket_table[i] == FREYA_INVALID_SOCKET) {
            socket_table[i] = sock;
            handle = (int)i + 1;
            break;
        }
    }
    net_unlock(&socket_table_lock);
    return handle;
}

static FreyaSocket socket_lookup(int64_t handle) {
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    net_lock(&socket_table_lock);
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready) {
        sock = socket_table[handle - 1];
    }
    net_unlock(&socket_table_lock);
    return sock;
}

/* Removes handle from the table and returns its socket, or
   FREYA_INVALID_SOCKET when the handle names no socket. The
   removal is atomic, so of two concurrent closes of one handle
   exactly one caller receives the socket to close. */
static FreyaSocket socket_take(int64_t handle) {
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    net_lock(&socket_table_lock);
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready) {
        sock = socket_table[handle - 1];
        socket_table[handle - 1] = FREYA_INVALID_SOCKET;
    }
    net_unlock(&socket_table_lock);
    return sock;
}

void freya_net_set_timeouts(FreyaSocket sock, int64_t timeout_ms) {
    int clamped = timeout_ms < 1 ? 1
                  : timeout_ms > 3600000 ? 3600000
                                         : (int)timeout_ms;
#if defined(_WIN32)
    DWORD value = (DWORD)clamped;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&value,
               sizeof value);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&value,
               sizeof value);
#else
    struct timeval value;
    value.tv_sec = clamped / 1000;
    value.tv_usec = (clamped % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof value);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &value, sizeof value);
#endif
}

int64_t freya_net_now_ms(void) {
#if defined(_WIN32)
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

/* Thread-local: the async HTTP worker reports its own
   timeouts without racing the event-loop thread. */
static _Thread_local int net_last_timed_out;
static _Thread_local int net_last_would_block;

int freya_net_last_timed_out(void) {
    return net_last_timed_out;
}

int freya_net_last_would_block(void) {
    return net_last_would_block;
}

static int socket_error_is_timeout(void) {
#if defined(_WIN32)
    return WSAGetLastError() == WSAETIMEDOUT;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

static int socket_error_is_would_block(void) {
#if defined(_WIN32)
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

int freya_net_set_nonblocking(FreyaSocket sock, int on);

static int socket_set_nonblocking(FreyaSocket sock, int on) {
#if defined(_WIN32)
    u_long mode = on ? 1 : 0;
    return ioctlsocket(sock, FIONBIO, &mode) == 0;
#else
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags < 0) {
        return 0;
    }
    flags = on ? flags | O_NONBLOCK : flags & ~O_NONBLOCK;
    return fcntl(sock, F_SETFL, flags) == 0;
#endif
}

int freya_net_set_nonblocking(FreyaSocket sock, int on) {
    return socket_set_nonblocking(sock, on);
}

int freya_net_wait(FreyaSocket sock, int want_write,
                   int64_t timeout_ms) {
    if (timeout_ms < 0) {
        timeout_ms = 0;
    }
#if defined(_WIN32)
    fd_set set;
    struct timeval timeout;
    int ready;
    FD_ZERO(&set);
    FD_SET(sock, &set);
    timeout.tv_sec = (long)(timeout_ms / 1000);
    timeout.tv_usec = (long)(timeout_ms % 1000) * 1000;
    ready = select(0, want_write ? NULL : &set,
                   want_write ? &set : NULL, NULL, &timeout);
    if (ready == 0) {
        return 0;
    }
    return ready > 0 ? 1 : -1;
#else
    struct pollfd pfd;
    int ready;
    pfd.fd = sock;
    pfd.events = want_write ? POLLOUT : POLLIN;
    pfd.revents = 0;
    do {
        ready = poll(&pfd, 1,
                     timeout_ms > 3600000 ? 3600000
                                           : (int)timeout_ms);
    } while (ready < 0 && errno == EINTR);
    if (ready == 0) {
        return 0;
    }
    return ready > 0 ? 1 : -1;
#endif
}

/* Waits for a nonblocking connect to finish, bounded by
   wait_ms. Returns 1 connected, 0 failed, -1 timed out. */
static int socket_wait_connected(FreyaSocket sock, int64_t wait_ms) {
#if defined(_WIN32)
    fd_set write_set;
    fd_set error_set;
    struct timeval timeout;
    int ready;
    FD_ZERO(&write_set);
    FD_ZERO(&error_set);
    FD_SET(sock, &write_set);
    FD_SET(sock, &error_set);
    timeout.tv_sec = (long)(wait_ms / 1000);
    timeout.tv_usec = (long)(wait_ms % 1000) * 1000;
    ready = select(0, NULL, &write_set, &error_set, &timeout);
    if (ready == 0) {
        return -1;
    }
    if (ready < 0 || FD_ISSET(sock, &error_set)) {
        return 0;
    }
    return 1;
#else
    struct pollfd pfd;
    int ready;
    int error = 0;
    socklen_t error_length = sizeof error;
    pfd.fd = sock;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    do {
        ready = poll(&pfd, 1, wait_ms > 3600000 ? 3600000
                                                : (int)wait_ms);
    } while (ready < 0 && errno == EINTR);
    if (ready == 0) {
        return -1;
    }
    if (ready < 0 ||
        getsockopt(sock, SOL_SOCKET, SO_ERROR, &error,
                   &error_length) != 0 ||
        error != 0) {
        return 0;
    }
    return 1;
#endif
}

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
typedef NetLock ResolveLock;
#define RESOLVE_LOCK_INIT NET_LOCK_INIT
static void resolve_lock(ResolveLock *lock) {
    net_lock(lock);
}
static void resolve_unlock(ResolveLock *lock) {
    net_unlock(lock);
}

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
        hints.ai_flags = AI_NUMERICHOST;
        if (resolve_call(host, service, &hints, out) != 0) {
            *error_out = "cannot resolve host";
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
            *error_out = "cannot resolve host";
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
            *error_out = "cannot resolve host";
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
            continue;
        }
        if (!socket_set_nonblocking(sock, 1)) {
            freya_net_close(sock);
            sock = FREYA_INVALID_SOCKET;
            continue;
        }
        if (connect(sock, at->ai_addr, (int)at->ai_addrlen) == 0) {
            connected = 1;
        }
#if defined(_WIN32)
        else if (WSAGetLastError() == WSAEWOULDBLOCK) {
            connected = socket_wait_connected(sock, wait);
        }
#else
        else if (errno == EINPROGRESS) {
            connected = socket_wait_connected(sock, wait);
        }
#endif
        else {
            connected = 0;
        }
        if (connected == 1 &&
            socket_set_nonblocking(sock, 0)) {
            break;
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
        *error_out = *timed_out_out == 2
                         ? "total timeout exceeded"
                         : *timed_out_out == 1
                               ? "connect timeout exceeded"
                               : "connect failed";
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
    *error_out = "cannot resolve host";
    return 0;
}

int freya_net_send_all(FreyaSocket sock, const char *data,
                       size_t length) {
    size_t sent = 0;
    while (sent < length) {
        size_t remaining = length - sent;
        int chunk = freya_net_send(sock, data + sent, remaining);
        if (chunk <= 0) {
            return 0;
        }
        sent += (size_t)chunk;
    }
    return 1;
}

int freya_net_send(FreyaSocket sock, const char *data,
                   size_t length) {
    int sent = (int)send(sock, data,
                         (int)(length > 65536 ? 65536 : length), 0);
    net_last_timed_out = sent < 0 && socket_error_is_timeout();
    net_last_would_block = sent < 0 && socket_error_is_would_block();
    return sent;
}

int freya_net_recv(FreyaSocket sock, char *data, size_t length) {
    int got = (int)recv(sock, data,
                        (int)(length > 65536 ? 65536 : length), 0);
    net_last_timed_out = got < 0 && socket_error_is_timeout();
    net_last_would_block = got < 0 && socket_error_is_would_block();
    return got;
}


/* ---------------------------------------------------------------- */
/* TCP handle API (include/freya/cpp_support.h). The VM dispatch
   and generated C++ programs share these exact semantics and
   error strings. */

int freya_tcp_connect(const char *host, int64_t port,
                      int64_t *handle_out,
                      const char **error_out) {
    const char *error = NULL;
    FreyaSocket sock;
    int handle;
    freya_net_init();
    if (host == NULL || port < 1 || port > 65535) {
        *error_out = "tcp_connect host or port is invalid";
        return 0;
    }
    sock = freya_net_connect(host, (int)port, &error);
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = error;
        return 0;
    }
    handle = socket_store(sock);
    if (handle == 0) {
        freya_net_close(sock);
        *error_out = "too many sockets";
        return 0;
    }
    *handle_out = handle;
    return 1;
}

int freya_tcp_listen(int64_t port, int64_t *handle_out,
                     const char **error_out) {
    FreyaSocket sock;
    struct sockaddr_in address;
    int reuse = 1;
    int handle;
    if (port < 0 || port > 65535 || !freya_net_init()) {
        *error_out = "tcp_listen port is invalid";
        return 0;
    }
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = "tcp_listen failed";
        return 0;
    }
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
               (const char *)&reuse, sizeof reuse);
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((unsigned short)port);
    if (bind(sock, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(sock, 16) != 0) {
        freya_net_close(sock);
        *error_out = "tcp_listen failed";
        return 0;
    }
    handle = socket_store(sock);
    if (handle == 0) {
        freya_net_close(sock);
        *error_out = "too many sockets";
        return 0;
    }
    *handle_out = handle;
    return 1;
}

int freya_tcp_accept(int64_t listener, int64_t *handle_out,
                     const char **error_out) {
    FreyaSocket sock = socket_lookup(listener);
    int handle;
    freya_net_init();
    sock = sock == FREYA_INVALID_SOCKET
               ? FREYA_INVALID_SOCKET
               : accept(sock, NULL, NULL);
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = "tcp_accept failed";
        return 0;
    }
    /* An accepted stream carries the same inactivity timeout
       as a connected one, so a peer that never sends bounds
       read and write instead of parking the thread forever. */
    freya_net_set_timeouts(sock, FREYA_SOCKET_TIMEOUT_MS);
    handle = socket_store(sock);
    if (handle == 0) {
        freya_net_close(sock);
        *error_out = "too many sockets";
        return 0;
    }
    *handle_out = handle;
    return 1;
}

int freya_tcp_read(int64_t handle, int64_t want,
                   char **data_out, size_t *length_out,
                   const char **error_out) {
    FreyaSocket sock = socket_lookup(handle);
    char *buffer;
    int got;
    *data_out = NULL;
    *length_out = 0;
    if (sock == FREYA_INVALID_SOCKET || want < 0 ||
        want > 1048576) {
        *error_out = "tcp_read failed";
        return 0;
    }
    buffer = (char *)malloc(want == 0 ? 1 : (size_t)want);
    if (buffer == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    got = want == 0 ? 0 : freya_net_recv(sock, buffer,
                                         (size_t)want);
    if (got < 0) {
        free(buffer);
        *error_out = "tcp_read failed";
        return 0;
    }
    *data_out = buffer;
    *length_out = (size_t)got;
    return 1;
}

int freya_tcp_write(int64_t handle, const char *data,
                    size_t length, int64_t *sent_out,
                    const char **error_out) {
    FreyaSocket sock = socket_lookup(handle);
    int sent;
    /* One send of the whole string, as the VM has always done;
       the length is capped at INT_MAX rather than truncated. */
    size_t capped = length > 2147483647u ? 2147483647u : length;
    sent = sock == FREYA_INVALID_SOCKET
               ? -1
               : (int)send(sock, data, (int)capped, 0);
    if (sent < 0) {
        *error_out = "tcp_write failed";
        return 0;
    }
    *sent_out = sent;
    return 1;
}

void freya_tcp_close(int64_t handle) {
    /* Take first, close second: the slot is already empty if
       another thread closes the same handle concurrently, and
       the socket is closed exactly once. */
    FreyaSocket sock = socket_take(handle);
    if (sock != FREYA_INVALID_SOCKET) {
        freya_net_close(sock);
    }
}
