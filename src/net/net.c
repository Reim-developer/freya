#define _POSIX_C_SOURCE 200809L

#include "net/net_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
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
 * closing twice is a no-op and a stale handle is a Failure, never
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

/* Sized past the usual per-process descriptor limit, so the
   table is never the binding constraint on concurrent
   connections: a server accepting a burst (the async HTTP
   pool opens dozens at once, and a second case beside it
   doubles that) must not run out of handles while the OS
   still has descriptors. At 64 entries it did, and the
   accept error killed the server loop for every later
   case. The table is a flat BSS array; lookup is O(1) and
   the free-slot scan is bounded by the table size. */
#define FREYA_SOCKET_TABLE_SIZE 4096
#define FREYA_SOCKET_TIMEOUT_MS 30000

static FreyaNetLock socket_table_lock = FREYA_NET_LOCK_INIT;
/* One slot per handle. generation increments on every store
   so an async borrow can tell its socket from a later socket
   that reused the slot; async_refs counts outstanding async
   borrows (the socket is nonblocking while any borrow is
   out); closing marks a handle closed while borrows remain,
   deferring the actual close to the last release. */
typedef struct {
    FreyaSocket sock;
    uint64_t generation;
    int async_refs;
    int closing;
} SocketSlot;
static SocketSlot socket_table[FREYA_SOCKET_TABLE_SIZE];
static int socket_table_ready;

void freya_net_close(FreyaSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

/* Graceful close for a stream the program is done with:
   shutdown the write side so FIN follows the queued output,
   then drain pending input briefly before closing. Closing
   a socket that still holds unread received data makes the
   kernel answer with RST instead of FIN, and on Windows
   that reset discards response bytes the peer has not read
   yet, so a server that wrote its response and closed at
   once intermittently failed its clients with a connection
   reset (the async-http-many differential case on MSVC
   runners). Draining first is the lingering close every
   HTTP server performs. The drain is bounded in both time
   and bytes: a peer that already closed answers EOF at
   once, a peer reading to EOF closes when it sees the FIN,
   and a peer that holds the connection open silently costs
   one short timeout, never the socket inactivity timeout.
   Shutdown and drain errors are ignored: an unconnected or
   listening socket has nothing to drain. */
void freya_net_close_graceful(FreyaSocket sock) {
    char sink[4096];
    int rounds;
    if (sock == FREYA_INVALID_SOCKET) {
        return;
    }
#if defined(_WIN32)
    shutdown(sock, SD_SEND);
#else
    shutdown(sock, SHUT_WR);
#endif
    freya_net_set_timeouts(sock, 100);
    for (rounds = 0; rounds < 16; rounds++) {
        if (recv(sock, sink, (int)sizeof sink, 0) <= 0) {
            break;
        }
    }
    freya_net_close(sock);
}

int freya_net_init(void) {
    static FreyaNetLock init_lock = FREYA_NET_LOCK_INIT;
    static int started;
    int ok = 1;
    freya_net_lock(&init_lock);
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
           surface as a Failure, not kill the process with
           SIGPIPE. */
        signal(SIGPIPE, SIG_IGN);
        started = 1;
#endif
    }
    freya_net_unlock(&init_lock);
    return ok;
}

/* Caller holds socket_table_lock. */
static void socket_table_init_locked(void) {
    size_t i;
    if (socket_table_ready) {
        return;
    }
    for (i = 0; i < FREYA_SOCKET_TABLE_SIZE; i++) {
        socket_table[i].sock = FREYA_INVALID_SOCKET;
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
    freya_net_lock(&socket_table_lock);
    socket_table_init_locked();
    for (i = 0; i < FREYA_SOCKET_TABLE_SIZE; i++) {
        if (socket_table[i].sock == FREYA_INVALID_SOCKET) {
            socket_table[i].sock = sock;
            socket_table[i].generation++;
            if (socket_table[i].generation == 0) {
                socket_table[i].generation = 1;
            }
            socket_table[i].async_refs = 0;
            socket_table[i].closing = 0;
            handle = (int)i + 1;
            break;
        }
    }
    freya_net_unlock(&socket_table_lock);
    return handle;
}

static FreyaSocket socket_lookup(int64_t handle) {
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    freya_net_lock(&socket_table_lock);
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready && !socket_table[handle - 1].closing) {
        sock = socket_table[handle - 1].sock;
    }
    freya_net_unlock(&socket_table_lock);
    return sock;
}

/* Removes handle from the table and returns its socket, or
   FREYA_INVALID_SOCKET when the handle names no socket. The
   removal is atomic, so of two concurrent closes of one handle
   exactly one caller receives the socket to close. A handle
   with async borrows outstanding is marked closing instead:
   the shutdown wakes every poller on the socket, lookups
   already fail, and the last borrow release performs the
   actual close, so no pending async operation ever touches
   a closed descriptor. */
static FreyaSocket socket_take(int64_t handle) {
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    FreyaSocket shutdown_sock = FREYA_INVALID_SOCKET;
    freya_net_lock(&socket_table_lock);
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready &&
        socket_table[handle - 1].sock != FREYA_INVALID_SOCKET &&
        !socket_table[handle - 1].closing) {
        if (socket_table[handle - 1].async_refs > 0) {
            socket_table[handle - 1].closing = 1;
            shutdown_sock = socket_table[handle - 1].sock;
        } else {
            sock = socket_table[handle - 1].sock;
            socket_table[handle - 1].sock =
                FREYA_INVALID_SOCKET;
        }
    }
    freya_net_unlock(&socket_table_lock);
    if (shutdown_sock != FREYA_INVALID_SOCKET) {
#if defined(_WIN32)
        shutdown(shutdown_sock, SD_BOTH);
#else
        shutdown(shutdown_sock, SHUT_RDWR);
#endif
    }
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

static _Thread_local int net_last_timed_out;

/* A signal delivered to the thread during a blocking socket
   call is not a connection event: the call resumes. Without
   the retry, an unrelated signal (a child exit handler, an
   embedder timer) surfaces as a spurious tcp Failure with
   EINTR, which is how the c-ares echo regression flaked on
   CI runners while passing everywhere else. */
static int socket_error_is_interrupted(void) {
#if defined(_WIN32)
    return WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}

static int socket_error_is_timeout(void) {
#if defined(_WIN32)
    return WSAGetLastError() == WSAETIMEDOUT;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

int freya_net_last_os_code(void) {
#if defined(_WIN32)
    return WSAGetLastError();
#else
    return errno;
#endif
}

const char *freya_net_os_error_text(int code) {
#if defined(_WIN32)
    static _Thread_local char text[256];
    DWORD length = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, (DWORD)code, 0, text, sizeof text, NULL);
    if (length == 0) {
        snprintf(text, sizeof text, "socket error %d", code);
        return text;
    }
    while (length > 0 &&
           (text[length - 1] == '\r' ||
            text[length - 1] == '\n' ||
            text[length - 1] == '.' ||
            text[length - 1] == ' ')) {
        text[--length] = '\0';
    }
    return text;
#else
    return strerror(code);
#endif
}

const char *freya_net_error_format(const char *format, ...) {
    static _Thread_local char buffer[640];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    return buffer;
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

/* Waits for a nonblocking connect to finish, bounded by
   wait_ms. Returns 1 connected, 0 failed, -1 timed out. */
int freya_net_wait_connected(FreyaSocket sock, int64_t wait_ms) {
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
    if (ready < 0) {
        return 0;
    }
    if (FD_ISSET(sock, &error_set)) {
        int error = 0;
        int error_length = (int)sizeof error;
        if (getsockopt(sock, SOL_SOCKET, SO_ERROR,
                       (char *)&error, &error_length) == 0 &&
            error != 0) {
            WSASetLastError(error);
        }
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
    if (ready < 0) {
        return 0;
    }
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &error,
                   &error_length) != 0) {
        return 0;
    }
    if (error != 0) {
        errno = error;
        return 0;
    }
    return 1;
#endif
}

int freya_net_send(FreyaSocket sock, const char *data,
                   size_t length) {
    int sent;
    do {
        sent = (int)send(
            sock, data,
            (int)(length > 65536 ? 65536 : length), 0);
    } while (sent < 0 && socket_error_is_interrupted());
    net_last_timed_out = sent < 0 && socket_error_is_timeout();
    return sent;
}

int freya_net_recv(FreyaSocket sock, char *data, size_t length) {
    int got;
    do {
        got = (int)recv(
            sock, data,
            (int)(length > 65536 ? 65536 : length), 0);
    } while (got < 0 && socket_error_is_interrupted());
    net_last_timed_out = got < 0 && socket_error_is_timeout();
    return got;
}



/* ---------------------------------------------------------------- */
/* TCP handle API (include/freya/support.h): the exact
   semantics and error strings the VM dispatch exposes. */

/* "host:port" for the connected peer, for error context;
   NULL when the socket has no peer (a listener, a stale
   handle), in which case the message names the handle. */
static const char *peer_text(FreyaSocket sock, char *buffer,
                             size_t capacity) {
    struct sockaddr_storage address;
#if defined(_WIN32)
    int length = (int)sizeof address;
#else
    socklen_t length = (socklen_t)sizeof address;
#endif
    char host[64];
    unsigned port;
    if (sock == FREYA_INVALID_SOCKET ||
        getpeername(sock, (struct sockaddr *)&address,
                    &length) != 0) {
        return NULL;
    }
    if (address.ss_family == AF_INET) {
        const struct sockaddr_in *in =
            (const struct sockaddr_in *)&address;
        if (inet_ntop(AF_INET, &in->sin_addr, host,
                      sizeof host) == NULL) {
            return NULL;
        }
        port = ntohs(in->sin_port);
        snprintf(buffer, capacity, "%s:%u", host, port);
    } else if (address.ss_family == AF_INET6) {
        const struct sockaddr_in6 *in6 =
            (const struct sockaddr_in6 *)&address;
        if (inet_ntop(AF_INET6, &in6->sin6_addr, host,
                      sizeof host) == NULL) {
            return NULL;
        }
        port = ntohs(in6->sin6_port);
        snprintf(buffer, capacity, "[%s]:%u", host, port);
    } else {
        return NULL;
    }
    return buffer;
}

int freya_tcp_connect(const char *host, int64_t port,
                      int64_t *handle_out,
                      const char **error_out) {
    const char *error = NULL;
    FreyaSocket sock;
    int handle;
    freya_net_init();
    if (host == NULL || host[0] == '\0' || port < 1 ||
        port > 65535) {
        *error_out = freya_net_error_format(
            "tcp connect to %s:%lld failed: host must be "
            "non-empty and port must be in 1..65535",
            host == NULL ? "(null)" : host, (long long)port);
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
        *error_out = freya_net_error_format(
            "tcp connect to %s:%lld failed: too many open "
            "sockets",
            host, (long long)port);
        return 0;
    }
    *handle_out = handle;
    return 1;
}

FreyaSocket freya_net_listen_socket(int64_t port,
                                    const char *failure_message,
                                    const char **error_out) {
    FreyaSocket sock;
    struct sockaddr_in address;
    int reuse = 1;
    int code;
    if (port < 0 || port > 65535) {
        *error_out = freya_net_error_format(
            "%s on port %lld failed: port must be in "
            "0..65535",
            failure_message, (long long)port);
        return FREYA_INVALID_SOCKET;
    }
    if (!freya_net_init()) {
        *error_out = freya_net_error_format(
            "%s on port %lld failed: cannot initialize "
            "networking",
            failure_message, (long long)port);
        return FREYA_INVALID_SOCKET;
    }
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock == FREYA_INVALID_SOCKET) {
        code = freya_net_last_os_code();
        *error_out = freya_net_error_format(
            "%s on port %lld failed: %s", failure_message,
            (long long)port, freya_net_os_error_text(code));
        return FREYA_INVALID_SOCKET;
    }
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
               (const char *)&reuse, sizeof reuse);
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((unsigned short)port);
    /* A backlog sized for connection bursts: a client that
       opens dozens of connections at once (the async HTTP
       pool does) overflows a small backlog before the accept
       loop drains it, and on Windows the excess connections
       are reset instead of queued. The OS caps the value at
       its own maximum. */
    if (bind(sock, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(sock, 512) != 0) {
        code = freya_net_last_os_code();
        freya_net_close(sock);
        *error_out = freya_net_error_format(
            "%s on port %lld failed: %s", failure_message,
            (long long)port, freya_net_os_error_text(code));
        return FREYA_INVALID_SOCKET;
    }
    return sock;
}

int freya_tcp_listen(int64_t port, int64_t *handle_out,
                     const char **error_out) {
    FreyaSocket sock;
    int handle;
    sock = freya_net_listen_socket(port, "tcp listen",
                                   error_out);
    if (sock == FREYA_INVALID_SOCKET) {
        return 0;
    }
    handle = socket_store(sock);
    if (handle == 0) {
        freya_net_close(sock);
        *error_out = freya_net_error_format(
            "tcp listen on port %lld failed: too many open "
            "sockets",
            (long long)port);
        return 0;
    }
    *handle_out = handle;
    return 1;
}

int freya_tcp_accept(int64_t listener, int64_t *handle_out,
                     const char **error_out) {
    FreyaSocket listener_sock = socket_lookup(listener);
    FreyaSocket sock;
    int handle;
    freya_net_init();
    if (listener_sock == FREYA_INVALID_SOCKET) {
        *error_out = freya_net_error_format(
            "tcp accept failed: handle %lld is not an open "
            "listener",
            (long long)listener);
        return 0;
    }
    do {
        sock = accept(listener_sock, NULL, NULL);
    } while (sock == FREYA_INVALID_SOCKET &&
             socket_error_is_interrupted());
    if (sock == FREYA_INVALID_SOCKET) {
        int code = freya_net_last_os_code();
        *error_out = freya_net_error_format(
            "tcp accept failed: %s",
            freya_net_os_error_text(code));
        return 0;
    }
    /* An accepted stream carries the same inactivity timeout
       as a connected one, so a peer that never sends bounds
       read and write instead of parking the thread forever. */
    freya_net_set_timeouts(sock, FREYA_SOCKET_TIMEOUT_MS);
    handle = socket_store(sock);
    if (handle == 0) {
        freya_net_close(sock);
        *error_out =
            "tcp accept failed: too many open sockets";
        return 0;
    }
    *handle_out = handle;
    return 1;
}

int freya_net_socket_local_port(FreyaSocket sock,
                                int64_t *port_out) {
    struct sockaddr_in address;
#if defined(_WIN32)
    int length = (int)sizeof address;
#else
    socklen_t length = (socklen_t)sizeof address;
#endif
    if (sock == FREYA_INVALID_SOCKET ||
        getsockname(sock, (struct sockaddr *)&address,
                    &length) != 0 ||
        address.sin_port == 0) {
        return 0;
    }
    *port_out = (int64_t)ntohs(address.sin_port);
    return 1;
}

int freya_tcp_local_port(int64_t listener, int64_t *port_out,
                         const char **error_out) {
    FreyaSocket sock = socket_lookup(listener);
    freya_net_init();
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = freya_net_error_format(
            "tcp local_port failed: handle %lld is not an "
            "open socket",
            (long long)listener);
        return 0;
    }
    if (!freya_net_socket_local_port(sock, port_out)) {
        int code = freya_net_last_os_code();
        *error_out = freya_net_error_format(
            "tcp local_port failed: %s",
            freya_net_os_error_text(code));
        return 0;
    }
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
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = freya_net_error_format(
            "tcp read failed: handle %lld is not an open "
            "stream",
            (long long)handle);
        return 0;
    }
    if (want < 0 || want > 1048576) {
        *error_out = freya_net_error_format(
            "tcp read failed: byte count %lld is outside "
            "0..1048576",
            (long long)want);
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
        int code = freya_net_last_os_code();
        char peer_buffer[96];
        const char *peer =
            peer_text(sock, peer_buffer, sizeof peer_buffer);
        free(buffer);
        if (net_last_timed_out) {
            *error_out = freya_net_error_format(
                "tcp read from %s timed out after %d ms of "
                "inactivity",
                peer == NULL ? "peer" : peer,
                FREYA_SOCKET_TIMEOUT_MS);
        } else {
            *error_out = freya_net_error_format(
                "tcp read from %s failed: %s",
                peer == NULL ? "peer" : peer,
                freya_net_os_error_text(code));
        }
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
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = freya_net_error_format(
            "tcp write failed: handle %lld is not an open "
            "stream",
            (long long)handle);
        return 0;
    }
    do {
        sent = (int)send(sock, data, (int)capped, 0);
    } while (sent < 0 && socket_error_is_interrupted());
    if (sent < 0) {
        int code = freya_net_last_os_code();
        char peer_buffer[96];
        const char *peer;
        int timed_out =
#if defined(_WIN32)
            code == WSAETIMEDOUT;
#else
            code == EAGAIN || code == EWOULDBLOCK;
#endif
        net_last_timed_out = timed_out;
        peer = peer_text(sock, peer_buffer, sizeof peer_buffer);
        if (timed_out) {
            *error_out = freya_net_error_format(
                "tcp write to %s timed out after %d ms of "
                "inactivity",
                peer == NULL ? "peer" : peer,
                FREYA_SOCKET_TIMEOUT_MS);
        } else {
            *error_out = freya_net_error_format(
                "tcp write to %s failed: %s",
                peer == NULL ? "peer" : peer,
                freya_net_os_error_text(code));
        }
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
        freya_net_close_graceful(sock);
    }
}

/* ---------------------------------------------------------------- */
/* Async TCP attempts (net_internal.h): the reactor waits for
   readiness, these functions make one nonblocking attempt.
   Error text is shared with the synchronous forms above so
   both surfaces fail identically. */

const char *freya_tcp_stale_failure(const char *operation,
                                    const char *kind,
                                    int64_t handle) {
    return freya_net_error_format(
        "%s failed: handle %lld is not an open %s", operation,
        (long long)handle, kind);
}

int freya_tcp_async_borrow(int64_t handle, const char *operation,
                           const char *kind,
                           FreyaSocket *sock_out,
                           uint64_t *generation_out,
                           const char **error_out) {
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    int first = 0;
    freya_net_init();
    freya_net_lock(&socket_table_lock);
    socket_table_init_locked();
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table[handle - 1].sock != FREYA_INVALID_SOCKET &&
        !socket_table[handle - 1].closing) {
        sock = socket_table[handle - 1].sock;
        *generation_out = socket_table[handle - 1].generation;
        first = socket_table[handle - 1].async_refs == 0;
        socket_table[handle - 1].async_refs++;
    }
    freya_net_unlock(&socket_table_lock);
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out =
            freya_tcp_stale_failure(operation, kind, handle);
        return 0;
    }
    if (first && !freya_net_set_nonblocking(sock, 1)) {
        int code = freya_net_last_os_code();
        freya_tcp_async_release(handle, *generation_out);
        *error_out = freya_net_error_format(
            "%s failed: %s", operation,
            freya_net_os_error_text(code));
        return 0;
    }
    *sock_out = sock;
    return 1;
}

int freya_tcp_async_still_open(int64_t handle,
                               uint64_t generation) {
    int open = 0;
    freya_net_lock(&socket_table_lock);
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready &&
        socket_table[handle - 1].sock != FREYA_INVALID_SOCKET &&
        !socket_table[handle - 1].closing &&
        socket_table[handle - 1].generation == generation) {
        open = 1;
    }
    freya_net_unlock(&socket_table_lock);
    return open;
}

void freya_tcp_async_release(int64_t handle,
                             uint64_t generation) {
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    int close_now = 0;
    int restore_blocking = 0;
    freya_net_lock(&socket_table_lock);
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready &&
        socket_table[handle - 1].sock != FREYA_INVALID_SOCKET &&
        socket_table[handle - 1].generation == generation &&
        socket_table[handle - 1].async_refs > 0) {
        sock = socket_table[handle - 1].sock;
        socket_table[handle - 1].async_refs--;
        if (socket_table[handle - 1].async_refs == 0) {
            if (socket_table[handle - 1].closing) {
                close_now = 1;
                socket_table[handle - 1].sock =
                    FREYA_INVALID_SOCKET;
                socket_table[handle - 1].closing = 0;
            } else {
                restore_blocking = 1;
            }
        }
    }
    freya_net_unlock(&socket_table_lock);
    if (close_now) {
        /* The close that marked the slot closing already
           shut the socket down; this is the deferred actual
           close, exactly once. */
        freya_net_close(sock);
    } else if (restore_blocking) {
        /* The last borrow ends: the socket is blocking again
           for the synchronous forms, with the timeouts it
           already carries. */
        freya_net_set_nonblocking(sock, 0);
    }
}

static int socket_would_block(void) {
#if defined(_WIN32)
    return WSAGetLastError() == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK;
#endif
}

int freya_tcp_try_read(FreyaSocket sock, char *data, size_t length,
                       size_t *got_out, int *os_code_out) {
    int got;
    *got_out = 0;
    *os_code_out = 0;
    if (length == 0) {
        return 1;
    }
    do {
        /* One recv of up to the caller's byte count, as the
           synchronous read does; the caller validated the
           count to 0..1048576. */
        got = (int)recv(sock, data, (int)length, 0);
    } while (got < 0 && socket_error_is_interrupted());
    if (got >= 0) {
        *got_out = (size_t)got;
        return 1;
    }
    if (socket_would_block()) {
        return 0;
    }
    *os_code_out = freya_net_last_os_code();
    return -1;
}

int freya_tcp_try_write(FreyaSocket sock, const char *data,
                        size_t length, int64_t *sent_out,
                        int *os_code_out) {
    int sent;
    size_t capped = length > 2147483647u ? 2147483647u : length;
    *sent_out = 0;
    *os_code_out = 0;
    if (length == 0) {
        return 1;
    }
    do {
        sent = (int)send(sock, data, (int)capped, 0);
    } while (sent < 0 && socket_error_is_interrupted());
    if (sent >= 0) {
        *sent_out = sent;
        return 1;
    }
    if (socket_would_block()) {
        return 0;
    }
    *os_code_out = freya_net_last_os_code();
    return -1;
}

int freya_tcp_try_accept(FreyaSocket listener,
                         int64_t *handle_out, int *os_code_out) {
    FreyaSocket sock;
    int handle;
    *os_code_out = 0;
    do {
        sock = accept(listener, NULL, NULL);
    } while (sock == FREYA_INVALID_SOCKET &&
             socket_error_is_interrupted());
    if (sock == FREYA_INVALID_SOCKET) {
        if (socket_would_block()) {
            return 0;
        }
        *os_code_out = freya_net_last_os_code();
        return -1;
    }
    /* The accepted stream carries the same inactivity
       timeout as the synchronous accept, and starts
       blocking: an async read on it borrows and switches it
       nonblocking like any other stream. */
    freya_net_set_timeouts(sock, FREYA_SOCKET_TIMEOUT_MS);
    freya_net_set_nonblocking(sock, 0);
    handle = socket_store(sock);
    if (handle == 0) {
        freya_net_close(sock);
        return -1; /* os_code 0: too many open sockets */
    }
    *handle_out = handle;
    return 1;
}

const char *freya_tcp_read_failure(FreyaSocket sock, int os_code,
                                   int timed_out) {
    char peer_buffer[96];
    const char *peer =
        peer_text(sock, peer_buffer, sizeof peer_buffer);
    if (timed_out) {
        return freya_net_error_format(
            "tcp read from %s timed out after %d ms of "
            "inactivity",
            peer == NULL ? "peer" : peer,
            FREYA_SOCKET_TIMEOUT_MS);
    }
    return freya_net_error_format(
        "tcp read from %s failed: %s",
        peer == NULL ? "peer" : peer,
        freya_net_os_error_text(os_code));
}

const char *freya_tcp_write_failure(FreyaSocket sock, int os_code,
                                    int timed_out) {
    char peer_buffer[96];
    const char *peer =
        peer_text(sock, peer_buffer, sizeof peer_buffer);
    if (timed_out) {
        return freya_net_error_format(
            "tcp write to %s timed out after %d ms of "
            "inactivity",
            peer == NULL ? "peer" : peer,
            FREYA_SOCKET_TIMEOUT_MS);
    }
    return freya_net_error_format(
        "tcp write to %s failed: %s",
        peer == NULL ? "peer" : peer,
        freya_net_os_error_text(os_code));
}

const char *freya_tcp_accept_failure(int os_code) {
    if (os_code == 0) {
        return "tcp accept failed: too many open sockets";
    }
    return freya_net_error_format("tcp accept failed: %s",
                                  freya_net_os_error_text(os_code));
}

const char *freya_tcp_connect_failure(const char *host, int64_t port,
                                      int os_code, int timed_out) {
    if (timed_out) {
        return "connect timeout exceeded";
    }
    if (os_code != 0) {
        return freya_net_error_format(
            "connect to %s:%lld failed: %s", host,
            (long long)port, freya_net_os_error_text(os_code));
    }
    return freya_net_error_format("connect to %s:%lld failed", host,
                                  (long long)port);
}

int freya_tcp_store_connected(FreyaSocket sock, const char *host,
                              int64_t port, int64_t *handle_out,
                              const char **error_out) {
    int handle;
    if (!freya_net_set_nonblocking(sock, 0)) {
        int code = freya_net_last_os_code();
        *error_out = freya_tcp_connect_failure(host, port, code, 0);
        return 0;
    }
    freya_net_set_timeouts(sock, FREYA_SOCKET_TIMEOUT_MS);
    handle = socket_store(sock);
    if (handle == 0) {
        *error_out = freya_net_error_format(
            "tcp connect to %s:%lld failed: too many open "
            "sockets",
            host, (long long)port);
        return 0;
    }
    *handle_out = handle;
    return 1;
}
