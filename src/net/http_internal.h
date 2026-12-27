#ifndef FREYA_VM_HTTP_INTERNAL_H
#define FREYA_VM_HTTP_INTERNAL_H

#include "net/net_internal.h"

#include <stdint.h>

/* Shared internals of the HTTP/HTTPS client. Ownership is
 * unambiguous: libcurl owns HTTP transfer semantics end to
 * end, and Freya is a thin explicit wrapper over it.
 *
 *   http_curl.c  the wrapper: it maps the std/https API and
 *                its explicit policy (redirect budget and
 *                downgrade rule, proxy choice, cookie jar
 *                opt-in, accepted content codings, CA
 *                policy, timeouts) to libcurl options, and
 *                libcurl results and errors back to the API
 *                shape. Redirect following, cookies, proxy
 *                authentication and NO_PROXY matching,
 *                content-encoding decoding, and URL parsing
 *                are libcurl's; there is no Freya-side
 *                implementation of any of them. A prepared
 *                transfer is driven either synchronously on
 *                its own multi handle or asynchronously on a
 *                caller-owned multi handle through the
 *                socket and timer callbacks below, so no
 *                curl type reaches the reactor.
 *   http.c       API-shape validation (method, headers,
 *                argument ranges), the legacy get surface,
 *                and request execution into the wrapper.
 *
 * Policy is explicit, never ambient: redirects are followed
 * only up to the caller's budget, a proxy is used only when
 * the caller names one or opts into the environment, proxy
 * credentials come only from the explicit username and
 * password fields, and certificate verification is always
 * required with no insecure mode. */

#define FREYA_HTTP_RESPONSE_LIMIT (64u * 1024u * 1024u)
#define FREYA_HTTP_REQUEST_LIMIT (64u * 1024u * 1024u)
#define FREYA_HTTP_HEADER_LIMIT 65536u
#define FREYA_HTTP_MAX_HEADERS 128u
#define FREYA_HTTP_MAX_REDIRECTS 100

/* Growable byte buffer. Invariant: data is NULL or
   NUL-terminated at length, and failed is sticky so callers
   check once at the end. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    int failed;
} StrBuf;

char *freya_http_copy_range(const char *start, size_t length);
char *freya_http_dup_text(const char *text);
char *freya_http_dup_error(const char *message);
void freya_http_buf_append(StrBuf *buf, const char *data,
                           size_t length);
void freya_http_buf_append_text(StrBuf *buf, const char *text);
void freya_http_buf_append_integer(StrBuf *buf, long long value);
int freya_http_text_equal_ci(const char *left, const char *right);
int freya_http_range_equal_ci(const char *left, size_t length,
                              const char *right);
/* RFC 9110 token: the only shape a method or header name may
   take, so neither can inject a request line or header. */
int freya_http_is_token(const char *text, size_t length);

/* One validated header. Invariants: name is a token, value
   has no control bytes except tab and no leading or trailing
   whitespace, and neither is a header the client owns (Host,
   Content-Length, Connection, Transfer-Encoding,
   Proxy-Authorization, Proxy-Connection), so a caller header
   can never duplicate or override framing or credentials
   libcurl adds itself. */
typedef struct {
    char *name;
    char *value;
} HttpHeader;

typedef struct {
    HttpHeader *items;
    size_t count;
    size_t capacity;
} HeaderList;

void freya_http_headers_free(HeaderList *list);
int freya_http_headers_add_line(HeaderList *list, const char *line,
                                const char **error_out);
int freya_http_headers_has(const HeaderList *list,
                           const char *name);

/* Per-request timing policy. deadline_ms is on the
   freya_net_now_ms scale, 0 for no total deadline. */
typedef struct {
    int64_t connect_timeout_ms;
    int64_t read_timeout_ms;
    int64_t deadline_ms;
} HttpTiming;

/* Validates a target URL through libcurl's URL parser and
   the explicit policy around it (http/https only, no
   userinfo, no whitespace or control bytes). On success
   *is_https_out, *host_out (malloc'd, caller frees), and
   *port_out describe the authority for error messages and
   proxy choice; the transfer itself parses the URL again
   inside libcurl. */
int freya_http_check_url(const char *text, int *is_https_out,
                         char **host_out, int *port_out,
                         const char **error_out);
/* Validates a proxy string through libcurl's URL parser:
   the scheme names the wire protocol (http, https, socks5,
   socks5h), or bare host:port when allow_bare is set (the
   environment convention, plain HTTP). Userinfo and a path
   or query are errors. *kind_out is a CURLPROXY_* value
   rendered as int so this header stays curl-free, or -1
   for none; *is_https_proxy_out marks an https:// proxy. */
int freya_http_check_proxy(const char *text, int allow_bare,
                           int *kind_out,
                           int *is_https_proxy_out,
                           const char **error_out);

/* One prepared libcurl transfer (http_curl.c) and one
   libcurl multi handle, both opaque so this header and the
   reactor stay curl-free. The request is borrowed by the
   transfer until it is finished or freed: libcurl does not
   copy the request body, so the caller keeps the request
   alive for exactly that span. */
typedef struct FreyaHttpTransfer FreyaHttpTransfer;
typedef struct FreyaHttpMulti FreyaHttpMulti;

/* Socket interest for the multi handle: events is 1
   readable, 2 writable, 3 both, or 0 when the socket is
   removed. socket_data is the caller's per-socket slot,
   handed back on every later callback for that socket.
   Returning 0 fails the transfer that needed the socket. */
typedef int (*FreyaHttpSocketFn)(void *context,
                                 uint64_t socket_value,
                                 int events,
                                 void **socket_data);
/* The multi handle's next timeout: timeout_ms is -1 when
   no timer is needed, else the delay after which the
   caller calls freya_http_multi_timer_action. Returning 0
   fails the transfers on the handle. */
typedef int (*FreyaHttpTimerFn)(void *context,
                                int64_t timeout_ms);

/* Validates and prepares one request (http.c validation,
   http_curl.c option mapping). Returns 1 with a transfer
   ready to drive, or 0 with result holding the final
   Failure (validation or setup) and no transfer. */
int freya_http_request_begin(const FreyaHttpRequest *request,
                             FreyaHttpTransfer **transfer_out,
                             FreyaHttpResult *result);
/* Drives a prepared transfer to completion on its own
   multi handle in the calling thread, consuming it. This
   is the synchronous surface, unchanged. */
void freya_http_transfer_run_sync(FreyaHttpTransfer *transfer,
                                  FreyaHttpResult *result);
/* Whether the transfer reached its end (completion,
   failure, or a policy deadline) on a multi handle. */
int freya_http_transfer_is_done(
    const FreyaHttpTransfer *transfer);
/* Maps a finished transfer to the API result and consumes
   it. The transfer must be done and removed from its multi
   handle (or never added). */
void freya_http_transfer_finish(FreyaHttpTransfer *transfer,
                                FreyaHttpResult *result);
/* Discards a transfer without a result, for cancellation
   and VM destroy. It must be removed from its multi handle
   first; removal is the real cancellation. */
void freya_http_transfer_free(FreyaHttpTransfer *transfer);
/* The next Freya policy deadline (read inactivity once
   connected, or the total deadline) on the
   freya_net_now_ms scale, or 0 when none applies. The
   caller arms its one timer at the earliest of this and
   the multi handle's own timeout. */
int64_t freya_http_transfer_policy_deadline_ms(
    FreyaHttpTransfer *transfer);
/* Expires the transfer when a policy deadline passed:
   returns 1 and marks it done with the timeout Failure
   the synchronous poll loop produces. The caller removes
   it from the multi handle before finishing it. */
int freya_http_transfer_check_deadline(
    FreyaHttpTransfer *transfer, int64_t now_ms);

/* A multi handle driven through socket and timer
   callbacks (the async reactor), or with both NULL for
   the synchronous poll loop. */
FreyaHttpMulti *freya_http_multi_new(FreyaHttpSocketFn socket_fn,
                                     FreyaHttpTimerFn timer_fn,
                                     void *context);
void freya_http_multi_free(FreyaHttpMulti *multi);
/* Adds a transfer; socket and timer callbacks may fire
   during the call. Returns 0 on setup failure, with the
   transfer still the caller's to free. */
int freya_http_multi_add(FreyaHttpMulti *multi,
                         FreyaHttpTransfer *transfer);
/* Removes a transfer, cancelling it for real: libcurl
   closes its sockets and no callback for it fires again.
   Idempotent for a transfer not on the handle. */
void freya_http_multi_remove(FreyaHttpMulti *multi,
                             FreyaHttpTransfer *transfer);
/* Readiness for one socket (events as in the socket
   callback) and the timer expiry entry point. Both drive
   libcurl, which may fire socket and timer callbacks and
   mark transfers done; neither runs caller code beyond
   those callbacks. */
void freya_http_multi_socket_action(FreyaHttpMulti *multi,
                                    uint64_t socket_value,
                                    int events);
void freya_http_multi_timer_action(FreyaHttpMulti *multi);

#endif
