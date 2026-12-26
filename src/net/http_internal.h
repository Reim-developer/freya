#ifndef FREYA_VM_HTTP_INTERNAL_H
#define FREYA_VM_HTTP_INTERNAL_H

#include "net/net_internal.h"

#include <stdint.h>

/* Shared internals of the HTTP/HTTPS client, split by
 * responsibility:
 *
 *   http_url.c    owned-string helpers, URL parsing and
 *                    redirect resolution, request headers.
 *   http_proxy.c  proxy selection (explicit proxy_url,
 *                    environment opt-in, NO_PROXY matching)
 *                    and Basic proxy authentication.
 *   http_digest.c Digest proxy authentication.
 *   http_ntlm.c   NTLMv2 proxy authentication;
 *   http_ntlm_codec.c
 *                  its wire codec.
 *   http_socks.c  the SOCKS5 handshake.
 *   http_tls.c    TLS over mbedTLS with mandatory
 *                    certificate verification.
 *   http_response.c response parsing.
 *   http_conn.c   connection opening (direct, plain
 *                    proxy, CONNECT and SOCKS tunnels),
 *                    request construction, whole-response
 *                    reads.
 *   http_framed.c framed response reads and the plain
 *                    proxy NTLM legs.
 *   http.c        one hop with proxy authentication
 *                    negotiation, redirect policy, and
 *                    request execution.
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
/* Interim 1xx responses skipped before the final response.
   A few 100 Continue / 103 Early Hints are ordinary; a peer
   flooding them forever must not hold the request open, so
   both response readers stop at this cap. */
#define FREYA_HTTP_MAX_INTERIM_RESPONSES 16

/* Growable byte buffer for request construction. Invariant:
   data is NULL or NUL-terminated at length, and failed is
   sticky so callers check once at the end. */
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

/* A parsed http/https URL. Invariants: port is 1..65535,
   host is non-empty and bracket-free (an IPv6 literal loses
   its brackets; host_is_ipv6 remembers them for the Host
   header and authority rendering), path starts with '/' and
   carries the query string, and no field contains whitespace
   or control bytes, so nothing here can inject a header
   line. */
typedef struct {
    int is_https;
    int host_is_ipv6;
    int port;
    int port_explicit;
    char *host;
    char *path;
} FreyaUrl;

void freya_http_url_free(FreyaUrl *url);
/* Parses url into out; on failure returns 0 with a static
   message in *error_out and out left clean. */
int freya_http_parse_url(const char *url, FreyaUrl *out,
                         const char **error_out);
void freya_http_buf_append_authority(StrBuf *buf,
                                     const FreyaUrl *url,
                                     int always_port);
int freya_http_same_origin(const FreyaUrl *left,
                           const FreyaUrl *right);
char *freya_http_loop_key(const char *method, const FreyaUrl *url);
/* Resolves a Location value against the current URL, RFC
   3986 section 5.2. Returns a malloc'd absolute URL, or NULL
   with a static message in *error_out. */
char *freya_http_resolve_location(const FreyaUrl *base,
                                  const char *location,
                                  const char **error_out);

/* One validated header. Invariants: name is a token, value
   has no control bytes except tab and no leading or trailing
   whitespace, and neither is a header the client owns (Host,
   Content-Length, Connection, Transfer-Encoding,
   Proxy-Authorization, Proxy-Connection), so a caller header
   can never duplicate or override framing or credentials the
   client adds itself. */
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
void freya_http_headers_remove_if(HeaderList *list,
                                  int (*predicate)(const char *));
int freya_http_header_is_sensitive(const char *name);
int freya_http_header_is_content(const char *name);
int freya_http_headers_has(const HeaderList *list,
                           const char *name);

/* How the proxy connection itself is spoken. The scheme in
   proxy_url (or the environment value) names it explicitly:
   http:// is a plain HTTP proxy, https:// is an HTTP proxy
   reached over TLS verified against the proxy host,
   socks5:// is SOCKS5 with local DNS resolution, and
   socks5h:// is SOCKS5 with the hostname sent to the proxy
   for remote resolution. There is no defaulting between
   them: the DNS choice in particular is the caller's. */
typedef enum {
    FREYA_PROXY_NONE,
    FREYA_PROXY_HTTP,
    FREYA_PROXY_HTTPS,
    FREYA_PROXY_SOCKS5,
    FREYA_PROXY_SOCKS5H
} FreyaProxyKind;

/* The proxy chosen for one hop. Invariants: kind is
   FREYA_PROXY_NONE for a direct connection; otherwise proxy
   holds the proxy host and port (path is unused), username
   and password are copies of the explicit credential fields
   (NULL when unset, password NULL when empty), and
   basic_value is NULL or the complete "Basic ..." value
   built from them. Credentials are never parsed out of a
   URL. */
typedef struct {
    FreyaProxyKind kind;
    FreyaUrl proxy;
    char *username;
    char *password;
    char *basic_value;
    int allow_ntlm;
} ProxyChoice;

void freya_http_proxy_choice_free(ProxyChoice *choice);
/* Validates the explicit credential fields and builds the
   Basic Proxy-Authorization value, or NULL when no username
   is set. *error_out is set only on a malformed credential. */
char *freya_http_proxy_auth_value(const FreyaHttpRequest *request,
                                  const char **error_out);
/* Parses a proxy address into kind and host/port. allow_bare
   accepts the environment convention of bare host:port,
   which means a plain HTTP proxy. Userinfo, a path or
   query, and an unknown scheme are errors. */
int freya_http_parse_proxy(const char *text, int allow_bare,
                           FreyaProxyKind *kind_out,
                           FreyaUrl *out, const char **error_out);
/* Builds a Digest Proxy-Authorization value answering a
   Proxy-Authenticate challenge, for method and uri (the
   absolute-form URL on a plain-proxy hop, the authority on
   a CONNECT hop). Returns NULL with a static message in
   *error_out when the challenge is not a usable Digest
   challenge (unknown algorithm, auth-integer only, malformed). */
char *freya_http_digest_auth_value(const ProxyChoice *choice,
                                   const char *method,
                                   const char *uri,
                                   const char *challenge,
                                   int *stale_out,
                                   const char **error_out);
/* Chooses the proxy for one hop. An explicit proxy_url wins
   over the environment and is never bypassed by NO_PROXY;
   the environment is read only under use_env_proxy. */
/* NTLMv2 proxy authentication state: the Type 1 message is
   retained because the Message Integrity Check in Type 3
   covers Type 1, Type 2, and Type 3. The raw messages are
   credential-derived and are wiped on free. */
typedef struct {
    unsigned char *type1;
    size_t type1_length;
} FreyaNtlmHandshake;

void freya_http_ntlm_handshake_free(FreyaNtlmHandshake *handshake);
/* Builds the "NTLM <base64 Type 1>" Proxy-Authorization
   value and retains the raw Type 1 in handshake. */
char *freya_http_ntlm_type1_value(FreyaNtlmHandshake *handshake,
                                  const char **error_out);
/* Answers a Type 2 challenge ("NTLM <base64>") with the
   "NTLM <base64 Type 3>" value, using the explicit proxy
   credentials in choice. Only NTLMv2 is answered: a
   challenge without extended session security and target
   information is an error, never an NTLMv1 downgrade. */
char *freya_http_ntlm_type3_value(const ProxyChoice *choice,
                                  FreyaNtlmHandshake *handshake,
                                  const char *challenge,
                                  const char **error_out);
/* Computes an NTLMv2 Type 3 message from explicit inputs.
   This is the deterministic core of
   freya_http_ntlm_type3_value, exposed internally so tests
   can check it against the MS-NLMP example values without
   depending on the clock or the random source. Returns a
   malloc'd message; username is the bare user name and
   domain the domain name (either may be empty only where
   the caller has already validated the credential shape). */
unsigned char *freya_http_ntlm_type3_message(
    const char *username, const char *domain,
    const char *password, const unsigned char *type1,
    size_t type1_length, const unsigned char *type2,
    size_t type2_length, const unsigned char client_challenge[8],
    uint64_t timestamp_filetime, size_t *length_out,
    const char **error_out);
int freya_http_choose_proxy(const FreyaHttpRequest *request,
                            const FreyaUrl *target,
                            ProxyChoice *out,
                            const char **error_out);

/* One hop outcome: status and Location for the redirect
   policy, the Proxy-Authenticate challenge when a proxy
   answered 407, and body or error for the caller. Exactly
   one of result.body/result.error is set. */
typedef struct {
    int status;
    char *location;
    char *proxy_authenticate;
    FreyaHttpResult result;
} HopResult;

/* Per-request timing policy shared by every hop, proxy
   negotiation attempt, and TLS layer. deadline_ms is on the
   freya_net_now_ms scale, 0 for no total deadline. */
typedef struct {
    int64_t connect_timeout_ms;
    int64_t read_timeout_ms;
    int64_t deadline_ms;
} HttpTiming;

/* 0 when time remains, 2 when the total deadline passed. */
int freya_http_deadline_passed(const HttpTiming *timing);
/* Error text for a timeout kind: 1 read, 2 total. */
const char *freya_http_timeout_message(int kind);

void freya_http_hop_free(HopResult *hop);
/* Turns a complete raw response into a hop outcome. Takes
   ownership of response in all cases. */
void freya_http_parse_response(char *response, size_t length,
                               const char *method,
                               HopResult *hop);
/* Grows *buffer so it can hold length + extra + 1 bytes.
   Returns 0 on allocation failure or past the response
   cap. */
int freya_http_response_reserve(char **buffer, size_t *capacity,
                                size_t length, size_t extra);

/* One TLS session over a Conn (http_tls.c). The session
   for an https:// proxy lives in Conn.tls; the session for
   an https:// origin is created per hop over the Conn, so
   origin TLS nests inside proxy TLS when both apply. */
typedef struct FreyaHttpTls FreyaHttpTls;

/* A connected socket, an optional proxy TLS session, and
   bytes already read past the CONNECT response headers.
   Invariants: pending bytes are origin-layer bytes overread
   past the CONNECT response, delivered to the origin layer
   before any further recv, so TLS records that arrived in
   the same packet as the proxy's 200 response are never
   lost, and never fed back into the proxy TLS session; and
   send/recv go through the proxy TLS session when one is
   set, so nothing above this layer can accidentally speak
   plaintext to an https:// proxy. */
typedef struct {
    FreyaSocket sock;
    FreyaHttpTls *tls;
    char *pending;
    size_t pending_length;
    size_t pending_at;
    /* Timing for this connection and the first timeout that
       fired on it: 1 read inactivity, 2 total deadline.
       Every send/recv re-arms the socket timeout to the
       smaller of the read timeout and the time left, so a
       trickling peer cannot outlive the total deadline. */
    HttpTiming timing;
    int timed_out;
    /* The armed socket timeout is the total deadline, not read
       inactivity: a timeout firing then names the total
       deadline even when the clock has not quite reached it
       (timer granularity differs by platform). */
    int armed_total;
    /* Set while the HTTP/2 loop owns the socket: would-block
       is then flow control, not a timeout. */
    int nonblocking;
} Conn;

/* Arms the socket timeout for the next send/recv. Returns 0
   when the total deadline already passed. */
int freya_http_conn_arm_timeout(Conn *conn);

/* Records which timeout a failed socket operation hit. */
void freya_http_conn_note_failure(Conn *conn);

int freya_http_conn_recv(Conn *conn, char *data, size_t length);
int freya_http_conn_send_all(Conn *conn, const char *data,
                             size_t length);
void freya_http_conn_close(Conn *conn);

/* TLS handshake over conn with mandatory verification
   against host (SNI and hostname check share the name),
   trusting ca_pem when non-empty and the system roots
   otherwise. alpn is the NULL-terminated protocol list to
   offer. client_cert_pem and client_key_pem, when both
   non-empty, present a client certificate for mTLS; they
   are passed only for origin TLS, never for a proxy, so
   the credential cannot leak to an intermediary. Returns
   the session, or NULL with a malloc'd message in
   *error_out. The session borrows conn; free it before
   closing conn. */
FreyaHttpTls *freya_http_tls_connect(Conn *conn, const char *host,
                                     const char *ca_pem,
                                     const char **alpn,
                                     const char *client_cert_pem,
                                     const char *client_key_pem,
                                     char **error_out);
/* Negotiated ALPN protocol, or NULL when none was chosen. */
const char *freya_http_tls_alpn(FreyaHttpTls *tls);
/* One nonblocking step: bytes moved, 0 on orderly close
   (recv only), -2 would block, -1 error. */
int freya_http_conn_send_some(Conn *conn, const char *data,
                              size_t length);
int freya_http_conn_recv_some(Conn *conn, char *data,
                              size_t length);
int freya_http_tls_send_some(FreyaHttpTls *tls, const char *data,
                             size_t length);
int freya_http_tls_recv_some(FreyaHttpTls *tls, char *data,
                             size_t length);
int freya_http_tls_send_all(FreyaHttpTls *tls, const char *data,
                            size_t length);
int freya_http_tls_recv(FreyaHttpTls *tls, char *data,
                        size_t length);
void freya_http_tls_free(FreyaHttpTls *tls);

/* Content-encoding (http_encoding.c): parses the
   caller's accept_encoding list into a mask, and decodes a
   response body per its Content-Encoding headers. A coding
   outside the accepted mask, an unknown coding, and a
   corrupt or truncated body are errors. */
int freya_http_parse_accept_encoding(const char *text, int *mask_out,
                                     const char **error_out);
int freya_http_decode_body(char **headers, size_t header_count,
                           int accepted_mask, char **body_io,
                           size_t *length_io,
                           const char **error_out);

/* Cookie jar (http_cookie.c), explicit opt-in: entries
   in, updated entries out, nothing persisted implicitly. */
typedef struct FreyaCookieJar FreyaCookieJar;

FreyaCookieJar *freya_http_cookie_jar_new(char **entries,
                                          size_t entry_count,
                                          const char **error_out);
void freya_http_cookie_jar_free(FreyaCookieJar *jar);
void freya_http_cookie_jar_store_response(FreyaCookieJar *jar,
                                          const FreyaUrl *url,
                                          char **headers,
                                          size_t header_count);
/* Cookie header value for this hop, or NULL when nothing
   matches. Caller frees. */
char *freya_http_cookie_jar_header(FreyaCookieJar *jar,
                                   const FreyaUrl *url);
char **freya_http_cookie_jar_entries(FreyaCookieJar *jar,
                                     size_t *count_out);

/* HTTP/2 hop (http2.c) over nghttp2. origin_tls is the
   origin TLS session for https, NULL for h2c prior
   knowledge on a plain or tunneled connection. */
void freya_http2_fetch(Conn *conn, FreyaHttpTls *origin_tls,
                       const FreyaHttpRequest *request,
                       const FreyaUrl *url, const char *method,
                       const HeaderList *headers, const char *body,
                       size_t body_length, HopResult *hop);

/* SOCKS5 handshake on an already connected socket to the
   proxy: greeting, username/password authentication when
   credentials are set (never a silent downgrade to
   no-auth), and CONNECT to target. socks5:// resolves the
   target locally and sends an IP address; socks5h:// sends
   the hostname for remote resolution. On failure returns 0
   with a malloc'd message in *error_out. */
int freya_http_socks5_connect(Conn *conn, const FreyaUrl *target,
                              const ProxyChoice *choice,
                              char **error_out);

/* Base64 for proxy credentials (http_proxy.c), shared by
   Basic and NTLM. An encoding, not cryptography. */
char *freya_http_proxy_base64_encode(const char *data,
                                     size_t length);

/* Connection layer (http_conn.c) and framed reads
   (http_framed.c), shared with the hop logic in http.c. */
int freya_http_conn_read_headers(Conn *conn, char **block_out,
                                 size_t *length_out);
int freya_http_challenge_is_scheme(const char *challenge,
                                   const char *scheme);
void freya_http_read_framed_response(Conn *conn,
                                     const char *method,
                                     HopResult *hop,
                                     int *closed_out);
int freya_http_open_connection(const FreyaHttpRequest *request,
                               const HttpTiming *timing,
                               const FreyaUrl *target,
                               const ProxyChoice *proxy,
                               const char *auth_value, Conn *conn,
                               char **challenge_out,
                               char **error_out);
char *freya_http_build_request(const FreyaHttpRequest *request,
                               const char *method,
                               const FreyaUrl *url,
                               const HeaderList *headers,
                               const char *body,
                               size_t body_length,
                               const ProxyChoice *proxy,
                               const char *auth_value,
                               int keep_alive,
                               size_t *length_out);
void freya_http_fetch_over(Conn *conn, FreyaHttpTls *origin_tls,
                           const char *method,
                           const char *request,
                           size_t request_length, HopResult *hop);
void freya_http_fetch_framed(Conn *conn,
                             const FreyaHttpRequest *request,
                             const FreyaUrl *url,
                             const char *method,
                             const HeaderList *headers,
                             const char *body,
                             size_t body_length,
                             const ProxyChoice *proxy,
                             const char *auth_value,
                             int keep_alive, HopResult *hop,
                             int *closed_out);
void freya_http_plain_proxy_ntlm(Conn *conn,
                                 const FreyaHttpRequest *request,
                                 const FreyaUrl *url,
                                 const char *method,
                                 const HeaderList *headers,
                                 const char *body,
                                 size_t body_length,
                                 const ProxyChoice *proxy,
                                 int closed, HopResult *hop);

/* Header lookup in a raw header block (http_response.c),
   shared with the framed reader. */
int freya_http_find_header(const char *headers, const char *end,
                           const char *name,
                           const char **value_out,
                           size_t *length_out);
int freya_http_value_contains_token(const char *value,
                                    size_t length,
                                    const char *token);
/* Strict IP literal parsing (http_proxy.c), shared with
   the SOCKS5 handshake. */
int freya_http_parse_ipv4(const char *text, size_t length,
                          unsigned char octets[4]);
int freya_http_parse_ipv6(const char *text, size_t length,
                          unsigned char bytes[16]);

#endif
