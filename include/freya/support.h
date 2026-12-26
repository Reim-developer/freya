#ifndef FREYA_SUPPORT_H
#define FREYA_SUPPORT_H

#include <stddef.h>
#include <stdint.h>

/* Child processes behind std/process Command. The spec fields
   are borrowed for the spawn call; argv[0] is the program,
   resolved against the effective PATH (inherited unless
   env_clear, with env_remove dropped and env "NAME=value"
   overrides applied, last winning). stdin_piped feeds
   stdin_data and closes it; otherwise stdin is the null
   device. capture pipes stdout and stderr (each bounded at
   64 MiB); without it they are inherited. cwd "" keeps the
   current directory. A spawned child is a small integer
   handle into a process table, like TCP sockets; wait
   consumes it exactly once and fills the output (malloc'd,
   freya_command_output_free releases it), killing the child
   when timeout_ms (0 = no deadline) passes and reporting
   timed_out. status is the exit code, or -1 when signal
   names the terminating signal (POSIX) or the wait timed
   out. Spawn and wait return 0 with a malloc'd message in
   the error field on failure.

   interactive (spawn_piped) keeps all three pipes open
   instead: stdin_data is ignored, the caller feeds stdin
   with freya_command_write_stdin, drains stdout and stderr
   incrementally with freya_command_read_pipe, and closes
   stdin with freya_command_close_stdin; wait then closes
   stdin if still open and collects whatever output remains
   unread. Pipe reads and writes take an explicit positive
   timeout and never block past it: a read reports timed_out
   with no data, a write reports the bytes it managed. Read
   data is raw bytes and may split a multi-byte UTF-8
   sequence; the wait output of an interactive child is raw
   for the same reason (interactive in the output), while a
   captured child's output is validated UTF-8 by callers.
   Unread buffered output is bounded at 64 MiB per stream.
   Pipe operations on one child are not concurrent: a second
   one while another runs, or any after wait begins, is an
   error, never a crash. */
typedef struct {
    const char *const *argv;
    size_t argc;
    const char *stdin_data;
    size_t stdin_length;
    int stdin_piped;
    const char *const *env;
    size_t env_count;
    const char *const *env_remove;
    size_t env_remove_count;
    int env_clear;
    const char *cwd;
    int64_t timeout_ms;
    int capture;
    int interactive;
} FreyaCommandSpec;

typedef struct {
    int64_t status;
    int64_t signal;
    char *stdout_data;
    size_t stdout_length;
    char *stderr_data;
    size_t stderr_length;
    int timed_out;
    int interactive;
    char *error;
} FreyaCommandOutput;

/* One incremental pipe read: data is malloc'd (release with
   freya_command_pipe_read_free), eof means the stream is
   closed and drained, timed_out means the deadline passed
   with no data. Exactly one of data, eof, and timed_out
   describes a successful read. */
typedef struct {
    char *data;
    size_t length;
    int eof;
    int timed_out;
    char *error;
} FreyaPipeRead;

int freya_command_spawn(const FreyaCommandSpec *spec,
                        int64_t *handle_out, char **error_out);
int freya_command_wait(int64_t handle, int64_t timeout_ms,
                       FreyaCommandOutput *output);
int freya_command_kill(int64_t handle, char **error_out);
/* Interactive pipes; stream is 0 for stdout, 1 for stderr.
   Both take a positive timeout_ms. Write reports the bytes
   written, which is short of length only on timeout. */
int freya_command_write_stdin(int64_t handle, const char *data,
                              size_t length, int64_t timeout_ms,
                              int64_t *written_out,
                              char **error_out);
int freya_command_read_pipe(int64_t handle, int stream,
                            int64_t max_bytes, int64_t timeout_ms,
                            FreyaPipeRead *read_out);
int freya_command_close_stdin(int64_t handle, char **error_out);
void freya_command_pipe_read_free(FreyaPipeRead *read_out);
int64_t freya_command_id(int64_t handle);
int freya_command_run(const FreyaCommandSpec *spec,
                      FreyaCommandOutput *output);
void freya_command_output_free(FreyaCommandOutput *output);

#ifdef __cplusplus
extern "C" {
#endif

/* Support engine behind std/crypto, std/tcp, std/tls,
   std/https, and std/process: the cryptography, TCP, TLS
   server, HTTP/HTTPS, and child-process primitives the VM
   runs.
 *
 * The HTTP client is libcurl on its mbedTLS TLS backend
 * with HTTP/2 through nghttp2 and content-encoding
 * decoding over zlib and brotli, and hashes are mbedTLS:
 * none of it is hand-rolled. libcurl owns HTTP transfer
 * semantics end to end; this boundary maps explicit
 * Freya policy to libcurl and libcurl results back. Certificate verification is always required:
 * there is no insecure mode. The trust roots are, in order, an
 * explicit CA bundle in PEM form when the caller passes one,
 * the file named by SSL_CERT_FILE when set, and the platform
 * root store. When no roots can be loaded the request fails
 * instead of falling back. */

/* One HTTP(S) request, transport only: no Freya values cross
   this boundary, so a blocking-pool worker can run it off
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
    /* Explicit opt-in to NTLM proxy authentication. Proxy
       credentials are never sent preemptively: the client
       waits for the proxy challenge and answers
       Digest first, then NTLM, then Basic. Requires proxy
       credentials and an HTTP or HTTPS
       proxy. */
    int allow_ntlm_proxy_auth;
} FreyaHttpRequest;

void freya_http_request_free(FreyaHttpRequest *request);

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

/* Executes one request. The request fields are borrowed for
   the call; the result fields are malloc'd and owned by the
   caller (freya_http_result_free). */
void freya_http_request_execute(const FreyaHttpRequest *request,
                                FreyaHttpResult *result_out);

/* Legacy single GET with no redirect following and a direct
   connection: https.get_any_scheme, https.get, and
   https.get_ca keep exactly their original semantics. The URL
   and CA bundle arrive with lengths so embedded NUL bytes are
   diagnosed, never truncated silently, on the synchronous
   form. require_https selects the https-only surfaces, whose
   scheme check is case-insensitive synchronously and
   case-sensitive on the async form, exactly as the VM has
   always behaved; async_form also treats an empty CA bundle
   as system roots. has_ca distinguishes https.get (no bundle
   argument) from https.get_ca (bundle argument, possibly
   empty). */
void freya_http_legacy_get(const char *url, size_t url_length,
                           const char *ca_pem, size_t ca_length,
                           int has_ca, int require_https,
                           int async_form,
                           FreyaHttpResult *result_out);

/* TCP sockets. A handle is a small integer naming a socket in
   a process table; closing twice is a no-op and a stale handle
   is an error, never a crash. Distinct handles may be created,
   used, and closed concurrently from several threads (accept
   on one thread while connecting on another is the canonical
   shape); closing a handle concurrently with an operation on
   that same handle is the caller's synchronization. Connected
   and accepted streams carry a 30 second inactivity timeout
   on read and write. Every function returns 1 on success; on
   failure it returns 0 with a static message in *error_out,
   matching the std/tcp error strings. */
int freya_tcp_connect(const char *host, int64_t port,
                      int64_t *handle_out,
                      const char **error_out);
int freya_tcp_listen(int64_t port, int64_t *handle_out,
                     const char **error_out);
int freya_tcp_accept(int64_t listener, int64_t *handle_out,
                     const char **error_out);
/* One read of up to want bytes (0..1048576); *data_out is
   malloc'd and owned by the caller, *length_out is 0 at end
   of stream. */
int freya_tcp_read(int64_t handle, int64_t want,
                   char **data_out, size_t *length_out,
                   const char **error_out);
/* One write; *sent_out is the byte count the socket took. */
int freya_tcp_write(int64_t handle, const char *data,
                    size_t length, int64_t *sent_out,
                    const char **error_out);
void freya_tcp_close(int64_t handle);
/* The port a listener is bound to: the assigned port when
   bind asked for port 0. A stale handle is an error. */
int freya_tcp_local_port(int64_t listener, int64_t *port_out,
                         const char **error_out);

/* TLS server sockets (std/tls), the mirror of the TCP API
   above over mbedTLS. A listener is configured with an
   explicit certificate chain (leaf first) and private key
   in PEM form; there is no implicit certificate discovery
   and no plaintext fallback. The certificate and key are
   validated before the socket binds - parse, validity
   window for every certificate in the chain, and key
   pairing - so an expired certificate or a mismatched key
   fails at startup with the reason. The floor is TLS 1.2,
   ALPN offers only "http/1.1", no client certificate is
   requested, and session resumption is off. Accept returns
   when the TCP connection lands; the handshake completes
   on the first read or write, and a failed handshake
   (plain HTTP to a TLS port, a peer that does not finish
   the handshake within 10 seconds) is an error from that
   call
   naming the handshake, returned again by later calls on
   the same stream. Write sends all bytes or fails. Handles
   share the TCP handle rules: closing twice is a no-op, a
   stale handle is an error, distinct handles may be used
   concurrently, and closing the listener never invalidates
   a stream it accepted. Unlike the TCP errors, a TLS
   *error_out may carry detail (a date, the mbedTLS
   reason) formatted into a thread-local buffer: it is
   valid until the next TLS call on the same thread, so
   copy it before calling again. */
int freya_tls_listen(int64_t port, const char *cert_pem,
                     const char *key_pem, int64_t *handle_out,
                     const char **error_out);
int freya_tls_accept(int64_t listener, int64_t *handle_out,
                     const char **error_out);
/* One read of up to want bytes (0..1048576) after the
   handshake; *data_out is malloc'd and owned by the
   caller, *length_out is 0 at end of stream. */
int freya_tls_read(int64_t handle, int64_t want,
                   char **data_out, size_t *length_out,
                   const char **error_out);
/* All of data, or failure; *sent_out is length on success. */
int freya_tls_write(int64_t handle, const char *data,
                    size_t length, int64_t *sent_out,
                    const char **error_out);
void freya_tls_close(int64_t handle);
/* The port a TLS listener is bound to, as
   freya_tcp_local_port. */
int freya_tls_local_port(int64_t listener, int64_t *port_out,
                         const char **error_out);

/* SHA-256 and HMAC-SHA-256 as lowercase hex, computed by
   mbedTLS. out_hex holds 64 digits and a NUL terminator.
   HMAC returns 0 only when mbedTLS refuses the key. */
void freya_crypto_sha256_hex(const unsigned char *data,
                             size_t length, char out_hex[65]);
int freya_crypto_hmac_sha256_hex(const unsigned char *key,
                                 size_t key_length,
                                 const unsigned char *data,
                                 size_t length, char out_hex[65]);
/* SHA-256 of a file's exact bytes, streamed so the file is
   never materialized. Returns 0 when the file cannot be
   read to the end. */
int freya_crypto_sha256_file_hex(const char *path,
                                 char out_hex[65]);

#ifdef __cplusplus
}
#endif

#endif
