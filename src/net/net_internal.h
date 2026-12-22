#ifndef FREYA_NET_INTERNAL_H
#define FREYA_NET_INTERNAL_H

#include "freya/cpp_support.h"

/* Transport internals shared by the socket and HTTP engine in
   src/net/. No Freya value crosses this boundary: the VM
   dispatch in src/vm/vm_net.c and src/vm/vm_http.c converts
   values at the edge, and generated C++ programs call the
   public support API in include/freya/cpp_support.h. The
   engine is split by responsibility:
 *
 *   net.c          socket table, TCP handle API, raw
 *                  send/recv helpers
 *   net_resolve.c  bounded name resolution and connect
 *   http.c         hop logic, redirect policy, request
 *                  execution (see http_internal.h)
 *   http_url.c     URL parsing and request headers
 *   http_proxy.c   proxy selection and Basic auth
 *   http_digest.c  Digest proxy authentication
 *   http_ntlm.c    NTLMv2 proxy authentication;
 *   http_ntlm_codec.c
 *                  its wire codec
 *   http_socks.c   SOCKS5 handshake
 *   http_tls.c     TLS over mbedTLS, verification required
 *   http2.c        HTTP/2 over nghttp2
 *   http_cookie.c  cookie jar, explicit opt-in
 *   http_encoding.c gzip/deflate/brotli decoding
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

/* Initializes Winsock where needed and ignores SIGPIPE where
   it exists, so a peer abort surfaces as an error value, never
   a process exit. Returns 0 only when Winsock startup fails. */
int freya_net_init(void);

/* Connects to host:port, trying every resolved address. Name
   resolution and connection establishment together are bounded
   by the 30 second client timeout, and the socket timeout is
   applied to the connected socket. Returns the connected
   socket or FREYA_INVALID_SOCKET with a static error message
   in *error_out. */
FreyaSocket freya_net_connect(const char *host, int port,
                              const char **error_out);

/* The system resolver entry point, named so tests can
   substitute a resolver with controlled latency. This is an
   internal seam, not a user surface: production code never
   replaces it, and passing NULL restores getaddrinfo. The
   substitute has getaddrinfo's contract, including returning
   a freeaddrinfo-owned result. */
struct addrinfo;
typedef int (*FreyaResolveFn)(const char *host,
                              const char *service,
                              const struct addrinfo *hints,
                              struct addrinfo **out);
void freya_net_set_resolver(FreyaResolveFn resolver);

/* Monotonic milliseconds for deadlines; never wall time, so
   clock changes cannot extend or shorten a timeout. */
int64_t freya_net_now_ms(void);

/* Connects with an explicit connect timeout and an optional
   total deadline (freya_net_now_ms scale, 0 for none). Name
   resolution and connection establishment share the connect
   budget: resolution starts the budget, and the connect wait
   gets whatever remains, so neither phase can outlive it.
   The total deadline caps both phases when it expires first.
   *timed_out_out reports 1 for the connect budget and 2 for
   the total deadline; when the budget expires during
   resolution the error is "dns resolution timeout exceeded"
   (connect budget) or "total timeout exceeded" (total
   deadline), so the phase that timed out is named. The read
   timeout never bounds resolution. Resolution runs on a
   helper thread because getaddrinfo has no deadline; on
   timeout the caller returns at the deadline and the helper
   is abandoned to finish and free its own result, with the
   number of resolutions in flight capped. Numeric literals
   resolve synchronously and never touch the network. */
FreyaSocket freya_net_connect_timeout(const char *host, int port,
                                      int64_t connect_timeout_ms,
                                      int64_t deadline_ms,
                                      const char **error_out,
                                      int *timed_out_out);

/* Sets the socket send/receive inactivity timeout. */
void freya_net_set_timeouts(FreyaSocket sock, int64_t timeout_ms);

/* Whether the last send/recv failure on this thread was an
   inactivity timeout rather than a peer or network error. */
int freya_net_last_timed_out(void);

void freya_net_close(FreyaSocket sock);

/* Resolves host to its first address for a SOCKS5 proxy
   with local DNS: 4 bytes in addr with *is_ipv6 clear, or
   16 bytes with it set. Resolution gets its own connect
   budget, capped by the total deadline, with the same
   timeout errors as freya_net_connect_timeout. Returns 0
   with a static error message when resolution fails or
   times out, and *timed_out_out reports 1 or 2 as there.
   The caller asked for local resolution explicitly (the
   socks5:// scheme); remote DNS (socks5h://) never calls
   this. */
int freya_net_resolve_timeout(const char *host,
                              unsigned char addr[16],
                              int *is_ipv6,
                              int64_t connect_timeout_ms,
                              int64_t deadline_ms,
                              const char **error_out,
                              int *timed_out_out);

/* Sends all of data or returns 0. */
int freya_net_send_all(FreyaSocket sock, const char *data,
                       size_t length);

/* One send: bytes written or -1 on error. */
int freya_net_send(FreyaSocket sock, const char *data,
                   size_t length);

/* One recv: bytes read, 0 on orderly close, -1 on error. */
int freya_net_recv(FreyaSocket sock, char *data, size_t length);

/* Nonblocking mode for the HTTP/2 event loop, which must
   interleave nghttp2 send and recv without either blocking
   the other. */
int freya_net_set_nonblocking(FreyaSocket sock, int on);
/* Whether the last send/recv failure on this thread was
   would-block rather than a peer or network error. */
int freya_net_last_would_block(void);
/* Waits until sock is readable (want_write clear) or
   writable, bounded by timeout_ms. Returns 1 ready, 0 on
   timeout, -1 on error. */
int freya_net_wait(FreyaSocket sock, int want_write,
                   int64_t timeout_ms);


/* Waits for a nonblocking connect to finish, bounded by
   wait_ms. Returns 1 connected, 0 on timeout, -1 on error
   (net.c, shared with net_resolve.c). */
int freya_net_wait_connected(FreyaSocket sock, int64_t wait_ms);

#endif
