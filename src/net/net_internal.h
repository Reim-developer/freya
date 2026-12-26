#ifndef FREYA_NET_INTERNAL_H
#define FREYA_NET_INTERNAL_H

#include "freya/support.h"

/* Transport internals shared by the socket and HTTP engine in
   src/net/. No Freya value crosses this boundary: the VM
   dispatch in src/vm/vm_net.c and src/vm/vm_http.c converts
   values at the edge through the public support API in
   include/freya/support.h. The
   engine is split by responsibility:
 *
 *   net.c          socket table, TCP handle API, raw
 *                  send/recv helpers
 *   net_resolve.c  c-ares name resolution and connect
 *                  for the TCP handle API; DNS resolution
 *                  is c-ares, never hand-rolled
 *   http.c         API-shape validation and request
 *                  execution (see http_internal.h)
 *   http_curl.c    the thin explicit wrapper over libcurl,
 *                  which owns HTTP transfer semantics end
 *                  to end: redirects, cookies, proxy
 *                  authentication, content encoding, and
 *                  URL parsing are libcurl's
 *   tls_server.c   TLS server over mbedTLS (std/tls)
 *   crypto.c       SHA-256 and HMAC through mbedTLS
 */

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
typedef SOCKET FreyaSocket;
#define FREYA_INVALID_SOCKET INVALID_SOCKET
#else
typedef int FreyaSocket;
#define FREYA_INVALID_SOCKET (-1)
/* Waits for a nonblocking connect to finish, bounded by
   wait_ms. Returns 1 connected, 0 on timeout, -1 on error
   (net.c, shared with net_resolve.c). */
int freya_net_wait_connected(FreyaSocket sock, int64_t wait_ms);

#endif

/* The handle-table lock, shared by net.c and tls_server.c.
   Initialize a static with FREYA_NET_LOCK_INIT; the lock is
   never held across a blocking socket call, except the TLS
   handshake lock in tls_server.c, which serializes handshakes
   on one server config (its DRBG is not thread-safe) and
   nothing else. */
#if defined(_WIN32)
typedef SRWLOCK FreyaNetLock;
#define FREYA_NET_LOCK_INIT SRWLOCK_INIT
static inline void freya_net_lock(FreyaNetLock *lock) {
    AcquireSRWLockExclusive(lock);
}
static inline void freya_net_unlock(FreyaNetLock *lock) {
    ReleaseSRWLockExclusive(lock);
}
#else
#include <pthread.h>
typedef pthread_mutex_t FreyaNetLock;
#define FREYA_NET_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
static inline void freya_net_lock(FreyaNetLock *lock) {
    pthread_mutex_lock(lock);
}
static inline void freya_net_unlock(FreyaNetLock *lock) {
    pthread_mutex_unlock(lock);
}
#endif

/* Initializes Winsock where needed and ignores SIGPIPE where
   it exists, so a peer abort surfaces as an error value, never
   a process exit. Returns 0 only when Winsock startup fails. */
int freya_net_init(void);

/* Context-carrying error text for the handle APIs below.
   The error_out strings are thread-local: valid until the
   next net call on the same thread, which is how every
   caller already consumes them (the VM copies the text
   into a Freya string at once, and the HTTP
   layer duplicates it). freya_net_last_os_code captures the
   platform socket error (errno, or WSAGetLastError on
   Windows) and freya_net_os_error_text renders a captured
   code; capture first, format second, so an intervening
   call cannot replace the reason. */
int freya_net_last_os_code(void);
const char *freya_net_os_error_text(int code);
const char *freya_net_error_format(const char *format, ...);

/* Connects to host:port, trying every resolved address. Name
   resolution and connection establishment together are bounded
   by the 30 second client timeout, and the socket timeout is
   applied to the connected socket. Returns the connected
   socket or FREYA_INVALID_SOCKET with an error message
   naming the host, port, and OS reason in *error_out. */
FreyaSocket freya_net_connect(const char *host, int port,
                              const char **error_out);

/* Test seam for the c-ares resolver in net_resolve.c: the
   regression suite drives deadline expiry and in-flight
   cancellation deterministically, which the 30 second
   connect budget cannot. Resolves host for port no later
   than deadline_ms (freya_net_now_ms scale), counting the
   addresses; numeric literals bypass resolution entirely.
   servers_csv is NULL for the system configuration, or an
   explicit c-ares server list ("127.0.0.1:5353") the
   suite uses to stand a silent nameserver in front of
   the deadline; use_tcp forces DNS over TCP to that
   server, which the suite's NXDOMAIN fixture speaks. Returns 1 on success; on failure 0 with
   *error_out set and *timed_out_out naming deadline
   expiry, whose in-flight query was cancelled. Not part
   of the public API and never called by production
   code. */
int freya_net_resolve_for_test(const char *host, int64_t port,
                               int64_t deadline_ms,
                               const char *servers_csv, int use_tcp,
                               int64_t *address_count_out,
                               const char **error_out,
                               int *timed_out_out);

/* Monotonic milliseconds for deadlines; never wall time, so
   clock changes cannot extend or shorten a timeout. */
int64_t freya_net_now_ms(void);

/* Sets the socket send/receive inactivity timeout. */
void freya_net_set_timeouts(FreyaSocket sock, int64_t timeout_ms);

void freya_net_close(FreyaSocket sock);

/* Shutdown-write, briefly drain pending input, then close,
   so unread received data cannot turn the close into a
   reset that discards output the peer has not read yet.
   Bounded in time and bytes; see net.c. */
void freya_net_close_graceful(FreyaSocket sock);

/* The local port sock is bound to, or 0 when getsockname
   fails or the socket is unbound. Shared by the TCP and TLS
   listener handle APIs. */
int freya_net_socket_local_port(FreyaSocket sock,
                                int64_t *port_out);

/* Binds and listens on port on all interfaces (port 0 asks
   the system for a free port), shared by the TCP and TLS
   listener handle APIs so both have identical bind
   semantics. Returns the listening socket or
   FREYA_INVALID_SOCKET with a message in *error_out
   naming the caller's surface and the port and OS reason;
   failure_message is that surface ("tcp_listen" or
   "tls_listen"). */
FreyaSocket freya_net_listen_socket(int64_t port,
                                    const char *failure_message,
                                    const char **error_out);

/* One send: bytes written or -1 on error. */
int freya_net_send(FreyaSocket sock, const char *data,
                   size_t length);

/* One recv: bytes read, 0 on orderly close, -1 on error. */
int freya_net_recv(FreyaSocket sock, char *data, size_t length);

/* Nonblocking mode for the bounded connect in
   net_resolve.c. */
int freya_net_set_nonblocking(FreyaSocket sock, int on);

/* Waits for a nonblocking connect to finish, bounded by
   wait_ms. Returns 1 connected, 0 on timeout, -1 on error
   (net.c, shared with net_resolve.c). */
int freya_net_wait_connected(FreyaSocket sock, int64_t wait_ms);

#endif
