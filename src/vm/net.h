#ifndef FREYA_VM_NET_H
#define FREYA_VM_NET_H

#include "vm/internal.h"

/* Networking primitives, split by responsibility:
 *
 *   vm_net.c   socket table, TCP std functions, and the raw
 *              connect/send/recv helpers both sides share.
 *   vm_http*.c the HTTP/HTTPS client behind https.get_any_scheme,
 *              https.get, https.get_ca, and
 *              https.request, split by responsibility
 *              (see http_internal.h).
 *
 * Ownership: freya_vm_net_call consumes the owned args it is
 * given (argc of them, in declaration order) and returns an
 * owned Result value, or void after recording a capability
 * error. Callers must not release the args again.
 *
 * TLS is mbedTLS, never hand-rolled. Certificate verification
 * is always required: there is no insecure mode. The trust
 * roots are, in order, an explicit CA bundle in PEM form when
 * the caller passes one, the file named by SSL_CERT_FILE when
 * set, and the platform root store. When no roots can be
 * loaded the request fails instead of falling back. */

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
typedef SOCKET FreyaSocket;
#define FREYA_INVALID_SOCKET INVALID_SOCKET
#else
typedef int FreyaSocket;
#define FREYA_INVALID_SOCKET (-1)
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

/* Err variant of the Result enum at enum_index. */
FreyaValue freya_net_err(FreyaVm *vm, size_t enum_index,
                         const char *message);

/* NUL-terminated copy of a Freya string; embedded NUL bytes
   make it NULL, since a host or URL with one is never valid
   here. The caller frees the copy. */
char *freya_net_string_copy(FreyaValue value);

/* One HTTP(S) request, transport only: no Freya values cross
   this boundary, so the async worker thread can run it off
   the event loop. Every pointer is malloc'd and owned by the
   request; freya_http_request_free releases all of them.
 *
 * Invariants the engine relies on and validates before any
 * socket opens: method is an HTTP token; headers are
 * "Name: value" lines with a token name and no control bytes;
 * max_redirects is 0..100, where 0 means "do not follow";
 * empty proxy_url means no explicit proxy; proxy credentials
 * are explicit fields, never parsed out of a URL; the
 * environment proxy variables are read only when
 * use_env_proxy is set; ca_pem is NULL or empty for system
 * roots and applies to every https hop. */
/* HTTP version policy: AUTO negotiates HTTP/2 over ALPN for
   https and speaks HTTP/1.1 for plain http; HTTP11 pins
   HTTP/1.1; HTTP2 requires HTTP/2 (ALPN for https, prior
   knowledge for plain http) and fails rather than
   downgrading. */
typedef enum {
    FREYA_HTTP_VERSION_AUTO,
    FREYA_HTTP_VERSION_11,
    FREYA_HTTP_VERSION_2
} FreyaHttpVersion;

typedef struct {
    char *method;
    char *url;
    char **headers;
    size_t header_count;
    char *body;
    size_t body_length;
    int64_t max_redirects;
    int allow_https_downgrade;
    char *ca_pem;
    char *proxy_url;
    char *proxy_username;
    char *proxy_password;
    int use_env_proxy;
    /* Timeouts in milliseconds. Connect and read bound
       inactivity (0 selects the 30 second default); total
       bounds the whole request including redirects and
       proxy negotiation (0 disables it). */
    int64_t connect_timeout_ms;
    int64_t read_timeout_ms;
    int64_t total_timeout_ms;
    FreyaHttpVersion http_version;
    /* Content codings the caller accepts, as written
       ("gzip, deflate, br"); empty accepts none, so no
       Accept-Encoding header is sent and an encoded
       response is an error. */
    char *accept_encoding;
    /* Client certificate and key in PEM form for mTLS to
       the origin; both empty for none. Never presented to
       a proxy. */
    char *client_cert_pem;
    char *client_key_pem;
    /* Cookie jar opt-in: when set, cookie_jar entries are
       sent where they match and the updated jar returns in
       the result. Nothing is persisted implicitly. */
    int use_cookie_jar;
    char **cookie_jar;
    size_t cookie_jar_count;
    /* Explicit opt-in to NTLMv2 proxy authentication. When
       set, Basic credentials are not sent preemptively: the
       client waits for the proxy challenge and answers
       Digest first, then NTLM, then Basic. NTLMv1 is never
       used. Requires proxy credentials and an HTTP or HTTPS
       proxy. */
    int allow_ntlm_proxy_auth;
} FreyaHttpRequest;

void freya_http_request_free(FreyaHttpRequest *request);

/* Converts https.request arguments (argc of them, in the
   documented order) into an owned request. Does not consume
   the values. Returns 1 on success; on failure returns 0
   with a static message in *error_out and the request left
   clean. */
int freya_http_request_from_values(FreyaValue *args, size_t argc,
                                   FreyaHttpRequest *out,
                                   const char **error_out);

/* Exactly one of body/error is non-NULL on return; all
   fields are malloc'd and owned by the caller. On success
   status is the final response status and headers holds the
   final response headers as "Name: value" lines in wire
   order, duplicates preserved, so the full-result surface
   can expose them as typed values; the body-only surfaces
   ignore them. freya_http_result_free releases everything
   and zeroes the struct. */
typedef struct {
    int status;
    char **headers;
    size_t header_count;
    char *body;
    size_t body_length;
    char *error;
    /* Updated cookie jar entries when the request opted in,
       empty otherwise; and the negotiated protocol,
       "HTTP/1.1" or "HTTP/2". */
    char **cookies;
    size_t cookie_count;
    char *version;
} FreyaHttpResult;

void freya_http_result_free(FreyaHttpResult *result);

/* Converts a finished result into the Freya Result value:
   Ok(body), or Ok((status, headers, body, cookies, version))
   when full is set (https.request_full), and
   Err(message) on failure. Consumes the result fields
   either way. */
FreyaValue freya_http_result_value(FreyaVm *vm, size_t enum_index,
                                   FreyaHttpResult *result,
                                   int full);

void freya_vm_http_request(const FreyaHttpRequest *request,
                           FreyaHttpResult *result_out);

/* Legacy single GET with no redirect following and a direct
   connection: https.get_any_scheme, https.get, and
   https.get_ca keep exactly their original semantics. */
void freya_vm_http_get_url(const char *url, const char *ca_pem,
                           FreyaHttpResult *result_out);

/* HTTP std dispatch (vm_http.c): consumes args like
   freya_vm_net_call. */
FreyaValue freya_vm_http_call(FreyaVm *vm, FreyaStdFn id,
                              size_t argc, size_t enum_index,
                              FreyaValue *args, FreyaSpan span);

FreyaValue freya_vm_net_call(FreyaVm *vm, FreyaStdFn id,
                             size_t argc, size_t enum_index,
                             FreyaValue *args, FreyaSpan span);

#endif
