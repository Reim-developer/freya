#define _POSIX_C_SOURCE 200809L

#include "vm/http_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* HTTP/HTTPS client core: https.get_any_scheme, https.get,
 * https.get_ca, https.request, and
 * https.request_full.
 *
 * The client speaks HTTP/2 (nghttp2) and HTTP/1.1, decodes
 * chunked transfer encoding and gzip/deflate/brotli content
 * encoding (zlib/brotli), honors Content-Length, caps the
 * response at 64 MiB, and enforces the caller's explicit
 * connect, read, and total timeouts. A final 404 body is Ok like any
 * other body, and only transport, policy, and protocol
 * failures are Err; http_request_full additionally exposes
 * the final status and headers as typed values. Redirect
 * and proxy policy live in http_internal.h, vm_http_url.c,
 * and vm_http_proxy.c; TLS lives in vm_http_tls.c. */

/* ---------------------------------------------------------------- */
/* HTTP response                                                    */

/* Finds a header value in the header block [headers, end).
   Returns 1 and the trimmed value range when present. Header
   names match case-insensitively, per RFC 9110. */
static int find_header(const char *headers, const char *end,
                       const char *name, const char **value_out,
                       size_t *length_out) {
    size_t name_length = strlen(name);
    const char *line = headers;
    while (line < end) {
        const char *line_end = line;
        const char *colon;
        size_t i;
        int matches;
        /* The block end is the CR of the final CRLFCRLF, so
           the last header line has no CRLF inside the block:
           scan to the block end or an interior CRLF. Stopping
           one byte early truncates the last header's value. */
        while (line_end < end &&
               !(line_end + 1 < end && line_end[0] == '\r' &&
                 line_end[1] == '\n')) {
            line_end++;
        }
        colon = (const char *)memchr(line, ':',
                                     (size_t)(line_end - line));
        matches = colon != NULL &&
                  (size_t)(colon - line) == name_length;
        for (i = 0; matches && i < name_length; i++) {
            if (tolower((unsigned char)line[i]) !=
                tolower((unsigned char)name[i])) {
                matches = 0;
            }
        }
        if (matches) {
            const char *value = colon + 1;
            const char *value_end = line_end;
            while (value < value_end &&
                   (*value == ' ' || *value == '\t')) {
                value++;
            }
            while (value_end > value &&
                   (value_end[-1] == ' ' || value_end[-1] == '\t')) {
                value_end--;
            }
            *value_out = value;
            *length_out = (size_t)(value_end - value);
            return 1;
        }
        line = line_end + 2;
    }
    return 0;
}

static int value_contains_token(const char *value, size_t length,
                                const char *token) {
    size_t token_length = strlen(token);
    size_t i;
    if (length < token_length) {
        return 0;
    }
    for (i = 0; i + token_length <= length; i++) {
        size_t j;
        int matches = 1;
        for (j = 0; j < token_length; j++) {
            if (tolower((unsigned char)value[i + j]) !=
                tolower((unsigned char)token[j])) {
                matches = 0;
                break;
            }
        }
        if (matches) {
            return 1;
        }
    }
    return 0;
}

/* Decodes a chunked body in place. Returns the decoded
   length, or (size_t)-1 on a malformed chunk stream. Chunk
   extensions are skipped; trailers after the zero chunk are
   ignored. */
static size_t decode_chunked(char *data, size_t length) {
    size_t read_at = 0;
    size_t written = 0;
    for (;;) {
        size_t chunk_size = 0;
        int saw_digit = 0;
        while (read_at < length) {
            char c = data[read_at];
            int digit;
            if (c >= '0' && c <= '9') {
                digit = c - '0';
            } else if (c >= 'a' && c <= 'f') {
                digit = c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                digit = c - 'A' + 10;
            } else {
                break;
            }
            chunk_size = chunk_size * 16 + (size_t)digit;
            if (chunk_size > FREYA_HTTP_RESPONSE_LIMIT) {
                return (size_t)-1;
            }
            saw_digit = 1;
            read_at++;
        }
        if (!saw_digit) {
            return (size_t)-1;
        }
        while (read_at < length && data[read_at] != '\n') {
            read_at++; /* chunk extensions up to the line end */
        }
        if (read_at >= length) {
            return (size_t)-1;
        }
        read_at++; /* the LF */
        if (chunk_size == 0) {
            return written;
        }
        if (chunk_size > length - read_at) {
            return (size_t)-1;
        }
        memmove(data + written, data + read_at, chunk_size);
        written += chunk_size;
        read_at += chunk_size;
        if (read_at + 1 < length && data[read_at] == '\r' &&
            data[read_at + 1] == '\n') {
            read_at += 2;
        } else if (read_at < length && data[read_at] == '\n') {
            read_at++;
        } else {
            return (size_t)-1;
        }
    }
}

/* One hop outcome: status and Location for the redirect
   policy, body or error for the caller. Exactly one of
   result.body/result.error is set. */

void freya_http_result_free(FreyaHttpResult *result) {
    size_t i;
    for (i = 0; i < result->header_count; i++) {
        free(result->headers[i]);
    }
    free(result->headers);
    for (i = 0; i < result->cookie_count; i++) {
        free(result->cookies[i]);
    }
    free(result->cookies);
    free(result->version);
    free(result->body);
    free(result->error);
    memset(result, 0, sizeof *result);
}

int freya_http_deadline_passed(const HttpTiming *timing) {
    return timing->deadline_ms > 0 &&
           freya_net_now_ms() >= timing->deadline_ms;
}

const char *freya_http_timeout_message(int kind) {
    return kind == 2 ? "total timeout exceeded"
                     : "read timeout exceeded";
}

void freya_http_hop_free(HopResult *hop) {
    free(hop->location);
    free(hop->proxy_authenticate);
    freya_http_result_free(&hop->result);
    memset(hop, 0, sizeof *hop);
}

/* Collects the response headers in [headers, end) as
   "Name: value" lines in wire order, duplicates preserved,
   and picks the Proxy-Authenticate challenge to answer: a
   Digest challenge when one is offered, else an NTLM
   challenge, else the first challenge. Digest outranks
   NTLM because it needs no connection-oriented handshake
   and no legacy hash; whether NTLM is answered at all is
   the caller's explicit opt-in, checked later. The status line is skipped. Returns 0 on
   allocation failure or past the header line cap, which
   bounds a hostile peer's header flood. */
#define FREYA_HTTP_MAX_RESPONSE_HEADERS 1024u

static int collect_response_headers(const char *headers,
                                    const char *end,
                                    HopResult *hop) {
    const char *line = headers;
    /* Skip the status line. */
    while (line + 1 < end &&
           !(line[0] == '\r' && line[1] == '\n')) {
        line++;
    }
    line = line + 1 < end ? line + 2 : end;
    while (line < end) {
        const char *line_end = line;
        const char *colon;
        const char *value;
        const char *value_end;
        char *rendered;
        char **grown;
        while (line_end < end &&
               !(line_end + 1 < end && line_end[0] == '\r' &&
                 line_end[1] == '\n')) {
            line_end++;
        }
        colon = (const char *)memchr(line, ':',
                                     (size_t)(line_end - line));
        if (colon != NULL && colon > line) {
            value = colon + 1;
            value_end = line_end;
            while (value < value_end &&
                   (*value == ' ' || *value == '\t')) {
                value++;
            }
            while (value_end > value &&
                   (value_end[-1] == ' ' || value_end[-1] == '\t')) {
                value_end--;
            }
            if (hop->result.header_count >=
                FREYA_HTTP_MAX_RESPONSE_HEADERS) {
                return 0;
            }
            rendered = (char *)malloc(
                (size_t)(colon - line) + 2 +
                (size_t)(value_end - value) + 1);
            if (rendered == NULL) {
                return 0;
            }
            memcpy(rendered, line, (size_t)(colon - line));
            rendered[colon - line] = ':';
            rendered[colon - line + 1] = ' ';
            memcpy(rendered + (colon - line) + 2, value,
                   (size_t)(value_end - value));
            rendered[(colon - line) + 2 + (value_end - value)] =
                '\0';
            grown = (char **)realloc(
                hop->result.headers,
                (hop->result.header_count + 1) * sizeof *grown);
            if (grown == NULL) {
                free(rendered);
                return 0;
            }
            hop->result.headers = grown;
            hop->result.headers[hop->result.header_count++] =
                rendered;
            if (freya_http_range_equal_ci(
                    line, (size_t)(colon - line),
                    "proxy-authenticate")) {
                int rank =
                    (size_t)(value_end - value) >= 6 &&
                            freya_http_range_equal_ci(value, 6,
                                                      "Digest")
                        ? 2
                        : (size_t)(value_end - value) >= 4 &&
                                  freya_http_range_equal_ci(
                                      value, 4, "NTLM")
                              ? 1
                              : 0;
                int held_rank =
                    hop->proxy_authenticate == NULL
                        ? -1
                        : strlen(hop->proxy_authenticate) >= 6 &&
                                  freya_http_range_equal_ci(
                                      hop->proxy_authenticate, 6,
                                      "Digest")
                              ? 2
                              : strlen(hop->proxy_authenticate) >=
                                            4 &&
                                        freya_http_range_equal_ci(
                                            hop->proxy_authenticate,
                                            4, "NTLM")
                                    ? 1
                                    : 0;
                if (rank > held_rank) {
                    char *challenge = freya_http_copy_range(
                        value, (size_t)(value_end - value));
                    if (challenge == NULL) {
                        return 0;
                    }
                    free(hop->proxy_authenticate);
                    hop->proxy_authenticate = challenge;
                }
            }
        }
        line = line_end + 2;
    }
    return 1;
}

/* Turns a complete raw response into a hop outcome. Takes
   ownership of response in all cases. Interim 1xx responses
   (100 Continue, 103 Early Hints) are skipped: they carry
   no body and the final response follows in the same
   buffer. HEAD, 204, and 304 responses have no body by
   definition, whatever their headers claim. */
void freya_http_parse_response(char *response, size_t length,
                           const char *method, HopResult *hop) {
    size_t offset = 0;
    memset(hop, 0, sizeof *hop);
    for (;;) {
        char *headers_end = NULL;
        const char *value;
        size_t value_length;
        size_t i;
        int status;
        if (length - offset < 12 ||
            memcmp(response + offset, "HTTP/", 5) != 0) {
            free(response);
            hop->result.error = freya_http_dup_error("response is not HTTP");
            return;
        }
        /* Status line: HTTP/x.y SP ddd. */
        {
            const char *space =
                (const char *)memchr(response + offset, ' ',
                                     length - offset);
            if (space == NULL || space + 3 >= response + length ||
                !isdigit((unsigned char)space[1]) ||
                !isdigit((unsigned char)space[2]) ||
                !isdigit((unsigned char)space[3])) {
                free(response);
                hop->result.error =
                    freya_http_dup_error("response status line is malformed");
                return;
            }
            status = (space[1] - '0') * 100 + (space[2] - '0') * 10 +
                     (space[3] - '0');
        }
        for (i = offset; i + 3 < length; i++) {
            if (memcmp(response + i, "\r\n\r\n", 4) == 0) {
                headers_end = response + i;
                break;
            }
        }
        if (headers_end == NULL) {
            free(response);
            hop->result.error =
                freya_http_dup_error("response headers are incomplete");
            return;
        }
        if (status >= 100 && status < 200 && status != 101) {
            offset = (size_t)(headers_end + 4 - response);
            continue;
        }
        hop->status = status;
        hop->result.status = status;
        hop->result.version = freya_http_dup_text(
            memcmp(response + offset, "HTTP/1.0", 8) == 0
                ? "HTTP/1.0"
                : "HTTP/1.1");
        if (hop->result.version == NULL) {
            free(response);
            hop->result.error = freya_http_dup_error("out of memory");
            return;
        }
        if (!collect_response_headers(response + offset,
                                      headers_end, hop)) {
            free(response);
            freya_http_result_free(&hop->result);
            free(hop->proxy_authenticate);
            hop->proxy_authenticate = NULL;
            hop->result.error = freya_http_dup_error(
                "response has too many headers");
            return;
        }
        if (find_header(response + offset, headers_end, "location",
                        &value, &value_length) &&
            value_length > 0) {
            hop->location = freya_http_copy_range(value, value_length);
            if (hop->location == NULL) {
                free(response);
                hop->result.error = freya_http_dup_error("out of memory");
                return;
            }
        }
        {
            char *body = headers_end + 4;
            size_t body_length = length - (size_t)(body - response);
            if (freya_http_text_equal_ci(method, "HEAD") || status == 204 ||
                status == 304) {
                body_length = 0;
            } else if (find_header(response + offset, headers_end,
                                   "transfer-encoding", &value,
                                   &value_length) &&
                       value_contains_token(value, value_length,
                                            "chunked")) {
                body_length = decode_chunked(body, body_length);
                if (body_length == (size_t)-1) {
                    free(response);
                    free(hop->location);
                    hop->location = NULL;
                    hop->result.error = freya_http_dup_error(
                        "response chunked body is malformed");
                    return;
                }
            } else if (find_header(response + offset, headers_end,
                                   "content-length", &value,
                                   &value_length)) {
                size_t declared = 0;
                int valid = value_length > 0;
                for (i = 0; valid && i < value_length; i++) {
                    if (!isdigit((unsigned char)value[i])) {
                        valid = 0;
                        break;
                    }
                    declared = declared * 10 + (size_t)(value[i] - '0');
                    if (declared > FREYA_HTTP_RESPONSE_LIMIT) {
                        valid = 0;
                    }
                }
                if (!valid) {
                    free(response);
                    free(hop->location);
                    hop->location = NULL;
                    hop->result.error = freya_http_dup_error(
                        "response Content-Length is invalid");
                    return;
                }
                if (declared < body_length) {
                    body_length = declared;
                }
            }
            memmove(response, body, body_length);
            response[body_length] = '\0';
            hop->result.body = response;
            hop->result.body_length = body_length;
            return;
        }
    }
}

/* Grows *buffer so it can hold length + extra + 1 bytes.
   Returns 0 on allocation failure or past the response
   cap. */
int freya_http_response_reserve(char **buffer, size_t *capacity,
                            size_t length, size_t extra) {
    size_t needed = length + extra + 1;
    size_t next;
    char *grown;
    if (needed <= *capacity) {
        return 1;
    }
    if (needed > FREYA_HTTP_RESPONSE_LIMIT + 65536u) {
        return 0;
    }
    next = *capacity == 0 ? 8192 : *capacity;
    while (next < needed) {
        next *= 2;
    }
    grown = (char *)realloc(*buffer, next);
    if (grown == NULL) {
        return 0;
    }
    *buffer = grown;
    *capacity = next;
    return 1;
}

/* ---------------------------------------------------------------- */
/* One hop over a possibly tunneled connection                      */

/* Conn layer send/recv: pending origin bytes first, then
   the proxy TLS session when one is set, else the socket.
   The proxy session's own BIO does not come through here;
   it reads the socket directly (vm_http_tls.c). */
int freya_http_conn_arm_timeout(Conn *conn) {
    int64_t wait = conn->timing.read_timeout_ms;
    conn->armed_total = 0;
    if (conn->timing.deadline_ms > 0) {
        int64_t left = conn->timing.deadline_ms - freya_net_now_ms();
        if (left <= 0) {
            conn->timed_out = 2;
            return 0;
        }
        if (left <= wait) {
            wait = left;
            conn->armed_total = 1;
        }
    }
    if (wait > 0) {
        freya_net_set_timeouts(conn->sock, wait);
    }
    return 1;
}

void freya_http_conn_note_failure(Conn *conn) {
    if (conn->timed_out != 0) {
        return;
    }
    if (freya_http_deadline_passed(&conn->timing) ||
        (conn->armed_total && freya_net_last_timed_out())) {
        conn->timed_out = 2;
    } else if (freya_net_last_timed_out()) {
        conn->timed_out = 1;
    }
}

int freya_http_conn_recv(Conn *conn, char *data, size_t length) {
    int got;
    if (conn->pending_at < conn->pending_length) {
        size_t available = conn->pending_length - conn->pending_at;
        size_t take = available < length ? available : length;
        memcpy(data, conn->pending + conn->pending_at, take);
        conn->pending_at += take;
        if (conn->pending_at >= conn->pending_length) {
            free(conn->pending);
            conn->pending = NULL;
            conn->pending_length = 0;
            conn->pending_at = 0;
        }
        return (int)take;
    }
    if (!freya_http_conn_arm_timeout(conn)) {
        return -1;
    }
    got = conn->tls != NULL
              ? freya_http_tls_recv(conn->tls, data, length)
              : freya_net_recv(conn->sock, data, length);
    if (got < 0) {
        freya_http_conn_note_failure(conn);
    }
    return got;
}

int freya_http_conn_send_all(Conn *conn, const char *data,
                             size_t length) {
    int sent;
    if (!freya_http_conn_arm_timeout(conn)) {
        return 0;
    }
    sent = conn->tls != NULL
               ? freya_http_tls_send_all(conn->tls, data, length)
               : freya_net_send_all(conn->sock, data, length);
    if (!sent) {
        freya_http_conn_note_failure(conn);
    }
    return sent;
}

int freya_http_conn_recv_some(Conn *conn, char *data,
                              size_t length) {
    int got;
    if (conn->pending_at < conn->pending_length) {
        size_t available = conn->pending_length - conn->pending_at;
        size_t take = available < length ? available : length;
        memcpy(data, conn->pending + conn->pending_at, take);
        conn->pending_at += take;
        if (conn->pending_at >= conn->pending_length) {
            free(conn->pending);
            conn->pending = NULL;
            conn->pending_length = 0;
            conn->pending_at = 0;
        }
        return (int)take;
    }
    got = conn->tls != NULL
              ? freya_http_tls_recv_some(conn->tls, data, length)
              : freya_net_recv(conn->sock, data, length);
    if (got < 0 && got != -2 &&
        conn->tls == NULL && freya_net_last_would_block()) {
        return -2;
    }
    return got;
}

int freya_http_conn_send_some(Conn *conn, const char *data,
                              size_t length) {
    int sent = conn->tls != NULL
                   ? freya_http_tls_send_some(conn->tls, data,
                                              length)
                   : freya_net_send(conn->sock, data, length);
    if (sent < 0 && sent != -2 && conn->tls == NULL &&
        freya_net_last_would_block()) {
        return -2;
    }
    return sent;
}

void freya_http_conn_close(Conn *conn) {
    free(conn->pending);
    conn->pending = NULL;
    conn->pending_length = 0;
    conn->pending_at = 0;
    if (conn->tls != NULL) {
        freya_http_tls_free(conn->tls);
        conn->tls = NULL;
    }
    if (conn->sock != FREYA_INVALID_SOCKET) {
        freya_net_close(conn->sock);
        conn->sock = FREYA_INVALID_SOCKET;
    }
}

/* Reads a header block (through CRLFCRLF) from the socket,
   keeping any bytes past it as pending. Used for the
   CONNECT response, where the tunnel stream follows
   immediately. Returns 1 and the malloc'd block. */
static int conn_read_headers(Conn *conn, char **block_out,
                             size_t *length_out) {
    char *buffer = NULL;
    size_t length = 0;
    size_t capacity = 0;
    for (;;) {
        size_t i;
        int got;
        for (i = 0; length >= 4 && i + 3 < length; i++) {
            if (memcmp(buffer + i, "\r\n\r\n", 4) == 0) {
                size_t header_length = i + 4;
                if (length > header_length) {
                    free(conn->pending);
                    conn->pending = freya_http_copy_range(
                        buffer + header_length,
                        length - header_length);
                    if (conn->pending == NULL) {
                        free(buffer);
                        return 0;
                    }
                    conn->pending_length = length - header_length;
                    conn->pending_at = 0;
                }
                buffer[header_length] = '\0';
                *block_out = buffer;
                *length_out = header_length;
                return 1;
            }
        }
        if (length > FREYA_HTTP_HEADER_LIMIT ||
            !freya_http_response_reserve(&buffer, &capacity, length, 4096)) {
            free(buffer);
            return 0;
        }
        got = freya_http_conn_recv(conn, buffer + length, 4096);
        if (got <= 0) {
            free(buffer);
            return 0;
        }
        length += (size_t)got;
        buffer[length] = '\0';
    }
}

static int challenge_is_scheme(const char *challenge,
                               const char *scheme);
static void read_framed_response(Conn *conn, const char *method,
                                 HopResult *hop, int *closed_out);

/* Opens the connection for one hop: direct; through an
   HTTP or HTTPS proxy (absolute-form for an http target,
   CONNECT tunnel for https); or through a SOCKS5 tunnel for
   either. auth_value is the Proxy-Authorization value for
   this attempt (Basic first, Digest after a challenge) and
   ca_pem trusts both TLS layers. Returns 1 on success, 0
   with a malloc'd message in *error_out, and -1 when the
   proxy answered CONNECT with 407, with the challenge in
   *challenge_out (possibly NULL) for a Digest retry. */
static int open_connection(const FreyaHttpRequest *request,
                           const HttpTiming *timing,
                           const FreyaUrl *target,
                           const ProxyChoice *proxy,
                           const char *auth_value, Conn *conn,
                           char **challenge_out,
                           char **error_out) {
    const char *error = NULL;
    int timed_out = 0;
    memset(conn, 0, sizeof *conn);
    conn->sock = FREYA_INVALID_SOCKET;
    conn->timing = *timing;
    *challenge_out = NULL;
    if (proxy->kind == FREYA_PROXY_NONE) {
        conn->sock = freya_net_connect_timeout(
            target->host, target->port, timing->connect_timeout_ms,
            timing->deadline_ms, &error, &timed_out);
        if (conn->sock == FREYA_INVALID_SOCKET) {
            *error_out = freya_http_dup_error(error);
            return 0;
        }
        return 1;
    }
    conn->sock = freya_net_connect_timeout(
        proxy->proxy.host, proxy->proxy.port,
        timing->connect_timeout_ms, timing->deadline_ms, &error,
        &timed_out);
    if (conn->sock == FREYA_INVALID_SOCKET) {
        StrBuf message;
        memset(&message, 0, sizeof message);
        freya_http_buf_append_text(&message, "proxy connect failed: ");
        freya_http_buf_append_text(&message, error);
        *error_out = message.failed ? freya_http_dup_error("out of memory")
                                    : message.data;
        return 0;
    }
    if (proxy->kind == FREYA_PROXY_HTTPS) {
        /* TLS to the proxy itself, verified against the
           proxy host. ca_pem, when given, is the trust root
           for every TLS layer of the request. */
        {
            static const char *proxy_alpn[] = {"http/1.1",
                                                     NULL};
            conn->tls = freya_http_tls_connect(
                conn, proxy->proxy.host, request->ca_pem,
                proxy_alpn, NULL, NULL, error_out);
        }
        if (conn->tls == NULL) {
            freya_http_conn_close(conn);
            return 0;
        }
    }
    if (proxy->kind == FREYA_PROXY_SOCKS5 ||
        proxy->kind == FREYA_PROXY_SOCKS5H) {
        if (!freya_http_socks5_connect(conn, target, proxy,
                                       error_out)) {
            freya_http_conn_close(conn);
            return 0;
        }
        return 1; /* tunnel: origin-form request follows */
    }
    if (!target->is_https) {
        return 1; /* plain proxy: absolute-form request follows */
    }
    {
        /* CONNECT, with the NTLM legs on this connection
           when the caller opted in and the proxy challenges
           with NTLM. Digest and Basic challenges return to
           the caller for a retry on a fresh connection, as
           before. A 2xx answer opens the tunnel: bytes past
           its headers are origin bytes and stay pending. */
        FreyaNtlmHandshake handshake;
        char *owned_auth = NULL;
        const char *auth = auth_value;
        int ntlm_stage = 0;
        memset(&handshake, 0, sizeof handshake);
        for (;;) {
            StrBuf connect_request;
            HopResult probe;
            int closed = 1;
            int status;
            char *challenge;
            memset(&connect_request, 0, sizeof connect_request);
            freya_http_buf_append_text(&connect_request,
                                       "CONNECT ");
            if (target->host_is_ipv6) {
                freya_http_buf_append_text(&connect_request, "[");
            }
            freya_http_buf_append_text(&connect_request,
                                       target->host);
            if (target->host_is_ipv6) {
                freya_http_buf_append_text(&connect_request, "]");
            }
            freya_http_buf_append_text(&connect_request, ":");
            freya_http_buf_append_int(&connect_request,
                                      target->port);
            freya_http_buf_append_text(
                &connect_request, " HTTP/1.1\r\nHost: ");
            if (target->host_is_ipv6) {
                freya_http_buf_append_text(&connect_request, "[");
            }
            freya_http_buf_append_text(&connect_request,
                                       target->host);
            if (target->host_is_ipv6) {
                freya_http_buf_append_text(&connect_request, "]");
            }
            freya_http_buf_append_text(&connect_request, ":");
            freya_http_buf_append_int(&connect_request,
                                      target->port);
            freya_http_buf_append_text(&connect_request, "\r\n");
            if (auth != NULL) {
                freya_http_buf_append_text(
                    &connect_request, "Proxy-Authorization: ");
                freya_http_buf_append_text(&connect_request, auth);
                freya_http_buf_append_text(&connect_request, "\r\n");
            }
            freya_http_buf_append_text(
                &connect_request,
                "Proxy-Connection: keep-alive\r\n\r\n");
            if (connect_request.failed ||
                !freya_http_conn_send_all(conn,
                                          connect_request.data,
                                          connect_request.length)) {
                free(connect_request.data);
                free(owned_auth);
                freya_http_ntlm_handshake_free(&handshake);
                freya_http_conn_close(conn);
                *error_out =
                    freya_http_dup_error("proxy CONNECT send failed");
                return 0;
            }
            free(connect_request.data);
            read_framed_response(conn, "CONNECT", &probe, &closed);
            if (probe.result.error != NULL) {
                *error_out = probe.result.error;
                probe.result.error = NULL;
                freya_http_hop_free(&probe);
                free(owned_auth);
                freya_http_ntlm_handshake_free(&handshake);
                freya_http_conn_close(conn);
                return 0;
            }
            status = probe.status;
            challenge = probe.proxy_authenticate;
            probe.proxy_authenticate = NULL;
            freya_http_hop_free(&probe);
            if (status >= 200 && status < 300) {
                free(challenge);
                free(owned_auth);
                freya_http_ntlm_handshake_free(&handshake);
                return 1;
            }
            if (status != 407) {
                StrBuf message;
                free(challenge);
                free(owned_auth);
                freya_http_ntlm_handshake_free(&handshake);
                freya_http_conn_close(conn);
                memset(&message, 0, sizeof message);
                freya_http_buf_append_text(
                    &message,
                    "proxy CONNECT failed with status ");
                freya_http_buf_append_int(&message, status);
                *error_out = message.failed
                                 ? freya_http_dup_error(
                                       "out of memory")
                                 : message.data;
                return 0;
            }
            if (proxy->allow_ntlm && proxy->username != NULL &&
                challenge_is_scheme(challenge, "NTLM")) {
                const char *ntlm_error = NULL;
                char *next_auth = NULL;
                if (closed) {
                    free(challenge);
                    free(owned_auth);
                    freya_http_ntlm_handshake_free(&handshake);
                    freya_http_conn_close(conn);
                    *error_out = freya_http_dup_error(
                        "proxy closed the connection during "
                        "NTLM authentication");
                    return 0;
                }
                if (ntlm_stage == 0) {
                    next_auth = freya_http_ntlm_type1_value(
                        &handshake, &ntlm_error);
                    ntlm_stage = 1;
                } else if (ntlm_stage == 1 &&
                           challenge[4] != '\0') {
                    next_auth = freya_http_ntlm_type3_value(
                        proxy, &handshake, challenge, &ntlm_error);
                    ntlm_stage = 2;
                }
                free(challenge);
                if (next_auth == NULL) {
                    free(owned_auth);
                    freya_http_ntlm_handshake_free(&handshake);
                    freya_http_conn_close(conn);
                    *error_out = freya_http_dup_error(
                        ntlm_error != NULL
                            ? ntlm_error
                            : "proxy authentication required "
                              "(407)");
                    return 0;
                }
                free(owned_auth);
                owned_auth = next_auth;
                auth = owned_auth;
                continue;
            }
            *challenge_out = challenge;
            free(owned_auth);
            freya_http_ntlm_handshake_free(&handshake);
            freya_http_conn_close(conn);
            return -1;
        }
    }
}

/* Builds the request head and body for one hop. The target
   is origin-form normally and absolute-form for a plain
   HTTP proxy; Proxy-Authorization is added only on that
   plain-proxy hop, never inside a CONNECT tunnel, so proxy
   credentials cannot leak to the origin. */
static char *build_request(const FreyaHttpRequest *request,
                           const char *method, const FreyaUrl *url,
                           const HeaderList *headers,
                           const char *body, size_t body_length,
                           const ProxyChoice *proxy,
                           const char *auth_value, int keep_alive,
                           size_t *length_out) {
    StrBuf buf;
    size_t i;
    /* Absolute-form only for an HTTP(S) proxy with a plain
       http target. A SOCKS tunnel and a CONNECT tunnel both
       carry the origin-form request, and proxy credentials
       never enter either tunnel. */
    int plain_proxy =
        (proxy->kind == FREYA_PROXY_HTTP ||
         proxy->kind == FREYA_PROXY_HTTPS) &&
        !url->is_https;
    memset(&buf, 0, sizeof buf);
    freya_http_buf_append_text(&buf, method);
    freya_http_buf_append_text(&buf, " ");
    if (plain_proxy) {
        freya_http_buf_append_authority(&buf, url, 0);
    }
    freya_http_buf_append_text(&buf, url->path);
    freya_http_buf_append_text(&buf, " HTTP/1.1\r\nHost: ");
    if (url->host_is_ipv6) {
        freya_http_buf_append_text(&buf, "[");
    }
    freya_http_buf_append_text(&buf, url->host);
    if (url->host_is_ipv6) {
        freya_http_buf_append_text(&buf, "]");
    }
    if (url->port_explicit) {
        freya_http_buf_append_text(&buf, ":");
        freya_http_buf_append_int(&buf, url->port);
    }
    freya_http_buf_append_text(&buf, "\r\n");
    if (!freya_http_headers_has(headers, "accept")) {
        freya_http_buf_append_text(&buf, "Accept: */*\r\n");
    }
    if (request->accept_encoding != NULL &&
        request->accept_encoding[0] != '\0' &&
        !freya_http_headers_has(headers, "accept-encoding")) {
        freya_http_buf_append_text(&buf, "Accept-Encoding: ");
        freya_http_buf_append_text(&buf, request->accept_encoding);
        freya_http_buf_append_text(&buf, "\r\n");
    }
    for (i = 0; i < headers->count; i++) {
        freya_http_buf_append_text(&buf, headers->items[i].name);
        freya_http_buf_append_text(&buf, ": ");
        freya_http_buf_append_text(&buf, headers->items[i].value);
        freya_http_buf_append_text(&buf, "\r\n");
    }
    if (plain_proxy && auth_value != NULL) {
        freya_http_buf_append_text(&buf, "Proxy-Authorization: ");
        freya_http_buf_append_text(&buf, auth_value);
        freya_http_buf_append_text(&buf, "\r\n");
    }
    if (body_length > 0 || freya_http_text_equal_ci(method, "POST") ||
        freya_http_text_equal_ci(method, "PUT") ||
        freya_http_text_equal_ci(method, "PATCH")) {
        freya_http_buf_append_text(&buf, "Content-Length: ");
        freya_http_buf_append_int(&buf, (long long)body_length);
        freya_http_buf_append_text(&buf, "\r\n");
    }
    freya_http_buf_append_text(
        &buf, keep_alive ? "Connection: keep-alive\r\n\r\n"
                         : "Connection: close\r\n\r\n");
    if (body_length > 0) {
        freya_http_buf_append(&buf, body, body_length);
    }
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    *length_out = buf.length;
    return buf.data;
}

/* Sends the request and reads the whole response over the
   connection, through the origin TLS session when one is
   set and through the Conn (plain, or proxy TLS) otherwise. */
static void fetch_over(Conn *conn, FreyaHttpTls *origin_tls,
                       const char *method, const char *request,
                       size_t request_length, HopResult *hop) {
    char *response = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int sent;
    memset(hop, 0, sizeof *hop);
    sent = origin_tls != NULL
               ? freya_http_tls_send_all(origin_tls, request,
                                         request_length)
               : freya_http_conn_send_all(conn, request,
                                          request_length);
    if (!sent) {
        hop->result.error = freya_http_dup_error(
            conn->timed_out != 0
                ? freya_http_timeout_message(conn->timed_out)
                : "http send failed");
        return;
    }
    for (;;) {
        int got;
        if (!freya_http_response_reserve(&response, &capacity, length, 8192)) {
            free(response);
            hop->result.error = freya_http_dup_error("response is too large");
            return;
        }
        got = origin_tls != NULL
                  ? freya_http_tls_recv(origin_tls,
                                        response + length, 8192)
                  : freya_http_conn_recv(conn, response + length,
                                         8192);
        if (got < 0) {
            free(response);
            hop->result.error = freya_http_dup_error(
                conn->timed_out != 0
                    ? freya_http_timeout_message(conn->timed_out)
                    : "http read failed");
            return;
        }
        if (got == 0) {
            break;
        }
        length += (size_t)got;
    }
    if (response == NULL) {
        response = freya_http_copy_range("", 0);
        if (response == NULL) {
            hop->result.error = freya_http_dup_error("out of memory");
            return;
        }
    }
    response[length] = '\0';
    freya_http_parse_response(response, length, method, hop);
}

/* ---------------------------------------------------------------- */
/* Framed proxy responses (NTLM handshake legs)                     */

/* NTLM is connection-oriented: the Type 1 and Type 3 legs
   must travel on the connection that received the 407, so
   those responses are read by framing (Content-Length or
   chunked) instead of to end of stream, and any bytes past
   the frame stay pending for the next response. A response
   with neither framing nor a close is bodyless by HTTP
   rules; a close-framed response ends the connection, and
   the caller reports that when a handshake leg still
   needed it. */

static int challenge_is_scheme(const char *challenge,
                               const char *scheme) {
    size_t length = strlen(scheme);
    return challenge != NULL &&
           freya_http_range_equal_ci(challenge, length, scheme) &&
           (challenge[length] == '\0' ||
            challenge[length] == ' ' ||
            challenge[length] == '\t');
}

/* Parses a chunked body frame in data[0..length). Returns
   1 and the consumed length when the terminal chunk and
   its trailers are complete, 0 when more bytes could
   complete it, and -1 when it is malformed. */
static int chunked_frame_length(const char *data, size_t length,
                                size_t *consumed_out) {
    size_t at = 0;
    for (;;) {
        size_t chunk_size = 0;
        int saw_digit = 0;
        while (at < length) {
            char c = data[at];
            int digit;
            if (c >= '0' && c <= '9') {
                digit = c - '0';
            } else if (c >= 'a' && c <= 'f') {
                digit = c - 'a' + 10;
            } else if (c >= 'A' && c <= 'F') {
                digit = c - 'A' + 10;
            } else {
                break;
            }
            chunk_size = chunk_size * 16 + (size_t)digit;
            if (chunk_size > FREYA_HTTP_RESPONSE_LIMIT) {
                return -1;
            }
            saw_digit = 1;
            at++;
        }
        if (at >= length) {
            return 0;
        }
        if (!saw_digit) {
            return -1;
        }
        while (at < length && data[at] != '\n') {
            at++;
        }
        if (at >= length) {
            return 0;
        }
        at++;
        if (chunk_size == 0) {
            /* Trailer lines until an empty line. */
            for (;;) {
                size_t line_start = at;
                while (at < length && data[at] != '\n') {
                    at++;
                }
                if (at >= length) {
                    return 0;
                }
                at++;
                if (at - line_start <= 2) {
                    *consumed_out = at;
                    return 1;
                }
            }
        }
        if (length - at < chunk_size) {
            return 0;
        }
        at += chunk_size;
        if (at + 1 < length && data[at] == '\r' &&
            data[at + 1] == '\n') {
            at += 2;
        } else if (at < length && data[at] == '\n') {
            at++;
        } else if (at >= length) {
            return 0;
        } else {
            return -1;
        }
    }
}

static void conn_set_pending(Conn *conn, const char *data,
                             size_t length) {
    free(conn->pending);
    conn->pending = NULL;
    conn->pending_length = 0;
    conn->pending_at = 0;
    if (length > 0) {
        conn->pending = freya_http_copy_range(data, length);
        if (conn->pending != NULL) {
            conn->pending_length = length;
        }
    }
}

/* Reads one framed response from conn into hop. The
   request has already been sent. *closed_out reports that
   the connection cannot carry another request. */
static void read_framed_response(Conn *conn, const char *method,
                                 HopResult *hop, int *closed_out) {
    memset(hop, 0, sizeof *hop);
    *closed_out = 1;
    for (;;) {
        char *block = NULL;
        size_t block_length = 0;
        int status = 0;
        const char *value;
        size_t value_length;
        char *body = NULL;
        size_t body_length = 0;
        size_t body_capacity = 0;
        int close_framed = 0;
        int chunked = 0;
        long long content_length = -1;
        if (!conn_read_headers(conn, &block, &block_length)) {
            hop->result.error = freya_http_dup_error(
                conn->timed_out != 0
                    ? freya_http_timeout_message(conn->timed_out)
                    : "http read failed");
            return;
        }
        if (block_length >= 12 && memcmp(block, "HTTP/", 5) == 0) {
            const char *space = strchr(block, ' ');
            if (space != NULL && isdigit((unsigned char)space[1]) &&
                isdigit((unsigned char)space[2]) &&
                isdigit((unsigned char)space[3])) {
                status = (space[1] - '0') * 100 +
                         (space[2] - '0') * 10 + (space[3] - '0');
            }
        }
        if (status == 0) {
            free(block);
            hop->result.error =
                freya_http_dup_error("response is not HTTP");
            return;
        }
        if (status >= 100 && status < 200 && status != 101) {
            free(block);
            continue;
        }
        if (find_header(block, block + block_length - 4,
                        "transfer-encoding", &value,
                        &value_length) &&
            value_contains_token(value, value_length, "chunked")) {
            chunked = 1;
        } else if (find_header(block, block + block_length - 4,
                               "content-length", &value,
                               &value_length)) {
            size_t i;
            content_length = 0;
            for (i = 0; i < value_length; i++) {
                if (!isdigit((unsigned char)value[i])) {
                    content_length = -2;
                    break;
                }
                content_length =
                    content_length * 10 + (value[i] - '0');
                if (content_length >
                    (long long)FREYA_HTTP_RESPONSE_LIMIT) {
                    content_length = -2;
                    break;
                }
            }
            if (value_length == 0) {
                content_length = -2;
            }
        }
        if (find_header(block, block + block_length - 4,
                        "connection", &value, &value_length) &&
            value_contains_token(value, value_length, "close")) {
            close_framed = 1;
        }
        if (memcmp(block, "HTTP/1.0", 8) == 0 &&
            !(find_header(block, block + block_length - 4,
                          "connection", &value, &value_length) &&
              value_contains_token(value, value_length,
                                   "keep-alive"))) {
            close_framed = 1;
        }
        if (freya_http_text_equal_ci(method, "HEAD") ||
            status == 204 || status == 304 ||
            (freya_http_text_equal_ci(method, "CONNECT") &&
             status >= 200 && status < 300)) {
            /* A successful CONNECT has no body: the tunnel
               stream follows the headers, whatever a
               Content-Length header claims. */
            chunked = 0;
            content_length = 0;
        }
        if (content_length == -2) {
            free(block);
            hop->result.error = freya_http_dup_error(
                "response Content-Length is invalid");
            return;
        }
        /* Read the body frame. Bytes past the frame are the
           next response and stay pending. */
        for (;;) {
            int complete = 0;
            int got;
            if (chunked) {
                size_t consumed = 0;
                int frame = chunked_frame_length(
                    body == NULL ? "" : body, body_length,
                    &consumed);
                if (frame < 0) {
                    free(block);
                    free(body);
                    hop->result.error = freya_http_dup_error(
                        "response chunked body is malformed");
                    return;
                }
                if (frame == 1) {
                    if (body_length > consumed) {
                        conn_set_pending(conn, body + consumed,
                                         body_length - consumed);
                    }
                    body_length = consumed;
                    complete = 1;
                }
            } else if (content_length >= 0) {
                if (body_length >= (size_t)content_length) {
                    if (body_length > (size_t)content_length) {
                        conn_set_pending(
                            conn, body + content_length,
                            body_length -
                                (size_t)content_length);
                    }
                    body_length = (size_t)content_length;
                    complete = 1;
                }
            } else if (!close_framed) {
                complete = 1;
            }
            if (complete) {
                break;
            }
            if (!freya_http_response_reserve(&body, &body_capacity,
                                             body_length, 8192)) {
                free(block);
                free(body);
                hop->result.error =
                    freya_http_dup_error("response is too large");
                return;
            }
            got = freya_http_conn_recv(conn, body + body_length,
                                       8192);
            if (got < 0) {
                free(block);
                free(body);
                hop->result.error = freya_http_dup_error(
                    conn->timed_out != 0
                        ? freya_http_timeout_message(
                              conn->timed_out)
                        : "http read failed");
                return;
            }
            if (got == 0) {
                if (chunked ||
                    (content_length >= 0 &&
                     body_length < (size_t)content_length)) {
                    free(block);
                    free(body);
                    hop->result.error = freya_http_dup_error(
                        "response body is truncated");
                    return;
                }
                close_framed = 1;
                break;
            }
            body_length += (size_t)got;
        }
        *closed_out = close_framed;
        {
            char *raw = (char *)malloc(block_length + body_length +
                                       1);
            if (raw == NULL) {
                free(block);
                free(body);
                hop->result.error =
                    freya_http_dup_error("out of memory");
                return;
            }
            memcpy(raw, block, block_length);
            if (body_length > 0) {
                memcpy(raw + block_length, body, body_length);
            }
            raw[block_length + body_length] = '\0';
            free(block);
            free(body);
            freya_http_parse_response(raw,
                                      block_length + body_length,
                                      method, hop);
            return;
        }
    }
}

static void fetch_framed(Conn *conn,
                         const FreyaHttpRequest *request,
                         const FreyaUrl *url, const char *method,
                         const HeaderList *headers,
                         const char *body, size_t body_length,
                         const ProxyChoice *proxy,
                         const char *auth_value, int keep_alive,
                         HopResult *hop, int *closed_out) {
    size_t request_length = 0;
    char *request_text = build_request(
        request, method, url, headers, body, body_length, proxy,
        auth_value, keep_alive, &request_length);
    memset(hop, 0, sizeof *hop);
    *closed_out = 1;
    if (request_text == NULL) {
        hop->result.error = freya_http_dup_error("out of memory");
        return;
    }
    if (!freya_http_conn_send_all(conn, request_text,
                                  request_length)) {
        free(request_text);
        hop->result.error = freya_http_dup_error(
            conn->timed_out != 0
                ? freya_http_timeout_message(conn->timed_out)
                : "http send failed");
        return;
    }
    free(request_text);
    read_framed_response(conn, method, hop, closed_out);
}

/* Runs the NTLM Type 1 and Type 3 legs on the connection
   that answered 407 with a bare NTLM challenge, replacing
   hop with the final response. */
static void plain_proxy_ntlm(Conn *conn,
                             const FreyaHttpRequest *request,
                             const FreyaUrl *url,
                             const char *method,
                             const HeaderList *headers,
                             const char *body, size_t body_length,
                             const ProxyChoice *proxy, int closed,
                             HopResult *hop) {
    FreyaNtlmHandshake handshake;
    const char *error = NULL;
    char *auth_value;
    int leg_closed = 1;
    memset(&handshake, 0, sizeof handshake);
    if (closed) {
        freya_http_hop_free(hop);
        memset(hop, 0, sizeof *hop);
        hop->result.error = freya_http_dup_error(
            "proxy closed the connection during NTLM "
            "authentication");
        return;
    }
    freya_http_hop_free(hop);
    memset(hop, 0, sizeof *hop);
    auth_value = freya_http_ntlm_type1_value(&handshake, &error);
    if (auth_value == NULL) {
        hop->result.error = freya_http_dup_error(error);
        return;
    }
    fetch_framed(conn, request, url, method, headers, body,
                 body_length, proxy, auth_value, 1, hop,
                 &leg_closed);
    free(auth_value);
    if (hop->result.error != NULL || hop->status != 407) {
        freya_http_ntlm_handshake_free(&handshake);
        return;
    }
    if (!challenge_is_scheme(hop->proxy_authenticate, "NTLM") ||
        hop->proxy_authenticate[4] == '\0') {
        freya_http_ntlm_handshake_free(&handshake);
        freya_http_hop_free(hop);
        memset(hop, 0, sizeof *hop);
        hop->result.error = freya_http_dup_error(
            "proxy authentication required (407)");
        return;
    }
    if (leg_closed) {
        freya_http_ntlm_handshake_free(&handshake);
        freya_http_hop_free(hop);
        memset(hop, 0, sizeof *hop);
        hop->result.error = freya_http_dup_error(
            "proxy closed the connection during NTLM "
            "authentication");
        return;
    }
    auth_value = freya_http_ntlm_type3_value(
        proxy, &handshake, hop->proxy_authenticate, &error);
    freya_http_ntlm_handshake_free(&handshake);
    freya_http_hop_free(hop);
    memset(hop, 0, sizeof *hop);
    if (auth_value == NULL) {
        hop->result.error = freya_http_dup_error(error);
        return;
    }
    fetch_framed(conn, request, url, method, headers, body,
                 body_length, proxy, auth_value, 0, hop,
                 &leg_closed);
    free(auth_value);
    if (hop->result.error == NULL && hop->status == 407) {
        freya_http_hop_free(hop);
        memset(hop, 0, sizeof *hop);
        hop->result.error = freya_http_dup_error(
            "proxy authentication required (407)");
    }
}

/* One hop, with proxy authentication negotiation. The first
   attempt carries Basic credentials when the caller gave
   them, unless the caller opted into NTLM: then no
   credential is sent preemptively and the proxy challenge
   decides, Digest first, then NTLM, then Basic. A 407
   answer carrying a Digest challenge is answered once with
   a Digest response on a fresh connection (the proxy did
   not forward the request, so resending the body is safe),
   and once more when the proxy reports the nonce stale.
   NTLM legs run on the connection that was challenged,
   inside open_connection for CONNECT and in
   plain_proxy_ntlm for a plain proxy. A 407 that cannot be
   answered is an error, never a body. SOCKS5 authentication
   happens inside its handshake and never reaches here. */
static void fetch_once(const FreyaHttpRequest *request,
                       const HttpTiming *timing,
                       const FreyaUrl *url, const char *method,
                       const HeaderList *headers, const char *body,
                       size_t body_length, HopResult *hop) {
    ProxyChoice proxy;
    const char *error = NULL;
    char *auth_value = NULL;
    int digest_attempts = 0;
    int basic_attempted = 0;
    memset(hop, 0, sizeof *hop);
    if (request->client_cert_pem != NULL &&
        request->client_cert_pem[0] != '\0' && !url->is_https) {
        hop->result.error = freya_http_dup_error(
            "a client certificate requires an https:// URL");
        return;
    }
    if (!freya_http_choose_proxy(request, url, &proxy, &error)) {
        hop->result.error = freya_http_dup_error(error);
        return;
    }
    if (request->http_version == FREYA_HTTP_VERSION_2 &&
        (proxy.kind == FREYA_PROXY_HTTP ||
         proxy.kind == FREYA_PROXY_HTTPS) &&
        !url->is_https) {
        /* A plain HTTP proxy speaks HTTP/1.1 absolute-form;
           requiring HTTP/2 there cannot be honored, and
           silently downgrading would break the explicit
           policy. Tunnel proxies (CONNECT, SOCKS) carry h2c
           or origin TLS and are unaffected. */
        freya_http_proxy_choice_free(&proxy);
        hop->result.error = freya_http_dup_error(
            "http_version 2 is not available through a plain "
            "http proxy");
        return;
    }
    if (proxy.basic_value != NULL && !proxy.allow_ntlm) {
        basic_attempted = 1;
        auth_value = freya_http_dup_text(proxy.basic_value);
        if (auth_value == NULL) {
            freya_http_proxy_choice_free(&proxy);
            hop->result.error = freya_http_dup_error("out of memory");
            return;
        }
    }
    for (;;) {
        Conn conn;
        char *challenge = NULL;
        char *request_text;
        size_t request_length = 0;
        FreyaHttpTls *origin_tls = NULL;
        int plain_proxy =
            (proxy.kind == FREYA_PROXY_HTTP ||
             proxy.kind == FREYA_PROXY_HTTPS) &&
            !url->is_https;
        int opened = open_connection(request, timing, url, &proxy,
                                     auth_value, &conn, &challenge,
                                     &hop->result.error);
        if (opened == 0) {
            free(challenge);
            break;
        }
        if (opened > 0) {
            request_text = NULL;
            if (url->is_https) {
                static const char *alpn_auto[] = {
                    "h2", "http/1.1", NULL};
                static const char *alpn_11[] = {"http/1.1",
                                                      NULL};
                static const char *alpn_2[] = {"h2", NULL};
                const char **alpn =
                    request->http_version == FREYA_HTTP_VERSION_11
                        ? alpn_11
                        : request->http_version ==
                                  FREYA_HTTP_VERSION_2
                              ? alpn_2
                              : alpn_auto;
                origin_tls = freya_http_tls_connect(
                    &conn, url->host, request->ca_pem, alpn,
                    request->client_cert_pem,
                    request->client_key_pem, &hop->result.error);
                if (origin_tls == NULL) {
                    freya_http_conn_close(&conn);
                    break;
                }
            }
            {
                const char *alpn = origin_tls != NULL
                                       ? freya_http_tls_alpn(
                                             origin_tls)
                                       : NULL;
                int use_h2 =
                    (alpn != NULL && strcmp(alpn, "h2") == 0) ||
                    (!url->is_https &&
                     request->http_version ==
                         FREYA_HTTP_VERSION_2);
                if (url->is_https &&
                    request->http_version ==
                        FREYA_HTTP_VERSION_2 &&
                    !use_h2) {
                    hop->result.error = freya_http_dup_error(
                        "server did not negotiate http/2");
                    freya_http_tls_free(origin_tls);
                    freya_http_conn_close(&conn);
                    break;
                }
                if (use_h2) {
                    freya_http2_fetch(&conn, origin_tls, request,
                                      url, method, headers, body,
                                      body_length, hop);
                } else if (plain_proxy && proxy.allow_ntlm &&
                           proxy.username != NULL) {
                    int closed = 1;
                    fetch_framed(&conn, request, url, method,
                                 headers, body, body_length,
                                 &proxy, auth_value, 1, hop,
                                 &closed);
                    if (hop->result.error == NULL &&
                        hop->status == 407 &&
                        challenge_is_scheme(
                            hop->proxy_authenticate, "NTLM")) {
                        plain_proxy_ntlm(
                            &conn, request, url, method, headers,
                            body, body_length, &proxy, closed, hop);
                    }
                } else {
                    request_text = build_request(
                        request, method, url, headers, body,
                        body_length, &proxy, auth_value, 0,
                        &request_length);
                    if (request_text == NULL) {
                        hop->result.error =
                            freya_http_dup_error("out of memory");
                    } else {
                        fetch_over(&conn, origin_tls, method,
                                   request_text, request_length,
                                   hop);
                        free(request_text);
                    }
                }
            }
            freya_http_tls_free(origin_tls);
            freya_http_conn_close(&conn);
            if (!(plain_proxy && hop->status == 407 &&
                  hop->result.error == NULL)) {
                break;
            }
            challenge = hop->proxy_authenticate;
            hop->proxy_authenticate = NULL;
            freya_http_hop_free(hop);
            memset(hop, 0, sizeof *hop);
        }
        /* A 407 to answer: CONNECT (opened < 0) or a
           plain-proxy response. */
        if (challenge_is_scheme(challenge, "Basic") &&
            proxy.username != NULL && !basic_attempted &&
            proxy.basic_value != NULL) {
            /* Only reachable under the NTLM opt-in, where
               Basic was withheld until challenged. */
            basic_attempted = 1;
            free(challenge);
            free(auth_value);
            auth_value = freya_http_dup_text(proxy.basic_value);
            if (auth_value == NULL) {
                hop->result.error =
                    freya_http_dup_error("out of memory");
                break;
            }
            continue;
        }
        {
            int stale = 0;
            const char *digest_error = NULL;
            char *digest = NULL;
            char *uri = NULL;
            if (challenge != NULL && proxy.username != NULL &&
                digest_attempts < 2) {
                if (plain_proxy) {
                    StrBuf buf;
                    memset(&buf, 0, sizeof buf);
                    freya_http_buf_append_authority(&buf, url, 0);
                    freya_http_buf_append_text(&buf, url->path);
                    uri = buf.failed ? NULL : buf.data;
                    if (buf.failed) {
                        free(buf.data);
                    }
                } else {
                    StrBuf buf;
                    memset(&buf, 0, sizeof buf);
                    if (url->host_is_ipv6) {
                        freya_http_buf_append_text(&buf, "[");
                    }
                    freya_http_buf_append_text(&buf, url->host);
                    if (url->host_is_ipv6) {
                        freya_http_buf_append_text(&buf, "]");
                    }
                    freya_http_buf_append_text(&buf, ":");
                    freya_http_buf_append_int(&buf, url->port);
                    uri = buf.failed ? NULL : buf.data;
                    if (buf.failed) {
                        free(buf.data);
                    }
                }
                if (uri != NULL) {
                    digest = freya_http_digest_auth_value(
                        &proxy,
                        plain_proxy ? method : "CONNECT", uri,
                        challenge, &stale, &digest_error);
                }
            }
            free(uri);
            free(challenge);
            if (digest == NULL ||
                (digest_attempts > 0 && !stale)) {
                free(digest);
                hop->result.error = freya_http_dup_error(
                    digest_error != NULL
                        ? digest_error
                        : "proxy authentication required (407)");
                break;
            }
            free(auth_value);
            auth_value = digest;
            digest_attempts++;
        }
    }
    free(auth_value);
    freya_http_proxy_choice_free(&proxy);
}

/* ---------------------------------------------------------------- */
/* Redirect policy                                                  */

static int status_is_redirect(int status) {
    return status == 301 || status == 302 || status == 303 ||
           status == 307 || status == 308;
}

/* Validates everything that does not depend on a hop, before
   any socket opens, and parses the caller's headers. */
static int validate_request(const FreyaHttpRequest *request,
                            HeaderList *headers,
                            const char **error_out) {
    size_t i;
    memset(headers, 0, sizeof *headers);
    if (request->method == NULL ||
        !freya_http_is_token(request->method, strlen(request->method)) ||
        strlen(request->method) > 32) {
        *error_out = "method must be an HTTP token";
        return 0;
    }
    if (request->url == NULL || request->url[0] == '\0') {
        *error_out = "URL must start with http:// or https://";
        return 0;
    }
    if (request->max_redirects < 0 ||
        request->max_redirects > FREYA_HTTP_MAX_REDIRECTS) {
        *error_out = "max_redirects must be between 0 and 100";
        return 0;
    }
    if (request->body_length > FREYA_HTTP_REQUEST_LIMIT) {
        *error_out = "request body is too large";
        return 0;
    }
    if (request->header_count > FREYA_HTTP_MAX_HEADERS) {
        *error_out = "too many headers";
        return 0;
    }
    for (i = 0; i < request->header_count; i++) {
        if (request->headers[i] == NULL ||
            strlen(request->headers[i]) > FREYA_HTTP_HEADER_LIMIT ||
            !freya_http_headers_add_line(headers, request->headers[i],
                              error_out)) {
            if (*error_out == NULL) {
                *error_out = "header line is too long";
            }
            freya_http_headers_free(headers);
            return 0;
        }
    }
    if (request->connect_timeout_ms < 0 ||
        request->connect_timeout_ms > 600000 ||
        request->read_timeout_ms < 0 ||
        request->read_timeout_ms > 600000 ||
        request->total_timeout_ms < 0 ||
        request->total_timeout_ms > 600000) {
        *error_out = "timeouts must be between 0 and 600000 "
                     "milliseconds";
        freya_http_headers_free(headers);
        return 0;
    }
    if ((request->client_cert_pem == NULL ||
         request->client_cert_pem[0] == '\0') !=
        (request->client_key_pem == NULL ||
         request->client_key_pem[0] == '\0')) {
        *error_out = "client certificate and key must be "
                     "given together";
        freya_http_headers_free(headers);
        return 0;
    }
    {
        int mask = 0;
        if (!freya_http_parse_accept_encoding(
                request->accept_encoding, &mask, error_out)) {
            freya_http_headers_free(headers);
            return 0;
        }
    }
    if (!request->use_cookie_jar && request->cookie_jar_count > 0) {
        *error_out = "cookie jar entries require the cookie "
                     "jar opt-in";
        freya_http_headers_free(headers);
        return 0;
    }
    /* Credential shape is validated even when no proxy ends
       up chosen, so a malformed explicit credential is never
       silently ignored. */
    {
        char *auth = freya_http_proxy_auth_value(request, error_out);
        free(auth);
        if (*error_out != NULL) {
            freya_http_headers_free(headers);
            return 0;
        }
    }
    if (request->allow_ntlm_proxy_auth &&
        (request->proxy_username == NULL ||
         request->proxy_username[0] == '\0')) {
        *error_out = "allow_ntlm_proxy_auth requires "
                     "proxy_username and proxy_password";
        freya_http_headers_free(headers);
        return 0;
    }
    if (request->proxy_url != NULL &&
        request->proxy_url[0] != '\0') {
        FreyaUrl proxy;
        FreyaProxyKind kind;
        if (!freya_http_parse_proxy(request->proxy_url, 0, &kind,
                                    &proxy, error_out)) {
            freya_http_headers_free(headers);
            return 0;
        }
        freya_http_url_free(&proxy);
        if (request->allow_ntlm_proxy_auth &&
            (kind == FREYA_PROXY_SOCKS5 ||
             kind == FREYA_PROXY_SOCKS5H)) {
            *error_out = "allow_ntlm_proxy_auth requires an "
                         "http:// or https:// proxy";
            freya_http_headers_free(headers);
            return 0;
        }
        if ((kind == FREYA_PROXY_SOCKS5 ||
             kind == FREYA_PROXY_SOCKS5H) &&
            ((request->proxy_username != NULL &&
              strlen(request->proxy_username) > 255) ||
             (request->proxy_password != NULL &&
              strlen(request->proxy_password) > 255))) {
            *error_out = "proxy credentials are too long for "
                         "SOCKS5";
            freya_http_headers_free(headers);
            return 0;
        }
    }
    return 1;
}

void freya_vm_http_request(const FreyaHttpRequest *request,
                           FreyaHttpResult *result) {
    HeaderList headers;
    const char *error = NULL;
    char *current_url = NULL;
    char *method = NULL;
    char *body = NULL;
    size_t body_length = 0;
    char **visited = NULL;
    size_t visited_count = 0;
    int64_t followed = 0;
    HttpTiming timing;
    int accepted_mask = 0;
    size_t i;
    FreyaCookieJar *jar = NULL;

    memset(result, 0, sizeof *result);
    timing.connect_timeout_ms = request->connect_timeout_ms > 0
                                    ? request->connect_timeout_ms
                                    : 30000;
    timing.read_timeout_ms = request->read_timeout_ms > 0
                                 ? request->read_timeout_ms
                                 : 30000;
    timing.deadline_ms = request->total_timeout_ms > 0
                             ? freya_net_now_ms() +
                                   request->total_timeout_ms
                             : 0;
    if (!validate_request(request, &headers, &error)) {
        result->error = freya_http_dup_error(error);
        return;
    }
    {
        const char *ignored = NULL;
        accepted_mask = 0;
        freya_http_parse_accept_encoding(request->accept_encoding,
                                         &accepted_mask, &ignored);
        /* A caller Accept-Encoding header overrides the
           argument on the wire, so decoding follows it. */
        for (i = 0; i < headers.count; i++) {
            if (freya_http_text_equal_ci(headers.items[i].name,
                                         "accept-encoding")) {
                int header_mask = 0;
                if (freya_http_parse_accept_encoding(
                        headers.items[i].value, &header_mask,
                        &ignored)) {
                    accepted_mask = header_mask;
                }
            }
        }
    }
    if (request->use_cookie_jar) {
        jar = freya_http_cookie_jar_new(request->cookie_jar,
                                        request->cookie_jar_count,
                                        &error);
        if (jar == NULL) {
            result->error = freya_http_dup_error(error);
            freya_http_headers_free(&headers);
            return;
        }
    }
    current_url = freya_http_dup_text(request->url);
    method = freya_http_dup_text(request->method);
    body = freya_http_copy_range(request->body == NULL ? "" : request->body,
                      request->body_length);
    body_length = request->body_length;
    if (current_url == NULL || method == NULL || body == NULL) {
        result->error = freya_http_dup_error("out of memory");
        goto done;
    }
    for (;;) {
        FreyaUrl url;
        HopResult hop;
        char *key;
        size_t hi;
        int seen = 0;
        if (freya_http_deadline_passed(&timing)) {
            result->error =
                freya_http_dup_error("total timeout exceeded");
            goto done;
        }
        if (!freya_http_parse_url(current_url, &url, &error)) {
            result->error = freya_http_dup_error(error);
            goto done;
        }
        key = freya_http_loop_key(method, &url);
        if (key == NULL) {
            freya_http_url_free(&url);
            result->error = freya_http_dup_error("out of memory");
            goto done;
        }
        for (hi = 0; hi < visited_count; hi++) {
            if (strcmp(visited[hi], key) == 0) {
                seen = 1;
                break;
            }
        }
        if (seen) {
            free(key);
            freya_http_url_free(&url);
            result->error = freya_http_dup_error("redirect loop detected");
            goto done;
        }
        {
            char **grown = (char **)realloc(
                visited, (visited_count + 1) * sizeof *grown);
            if (grown == NULL) {
                free(key);
                freya_http_url_free(&url);
                result->error = freya_http_dup_error("out of memory");
                goto done;
            }
            visited = grown;
            visited[visited_count++] = key;
        }
        {
            /* The jar Cookie header is per hop: it follows
               domain and path matching for this URL, and a
               caller Cookie header is kept and extended,
               never replaced. It is restored after the hop
               so redirects recompute it. */
            char *cookie_value =
                jar == NULL ? NULL
                            : freya_http_cookie_jar_header(jar, &url);
            long cookie_index = -1;
            char *saved_cookie = NULL;
            size_t h;
            if (cookie_value != NULL) {
                for (h = 0; h < headers.count; h++) {
                    if (freya_http_text_equal_ci(
                            headers.items[h].name, "cookie")) {
                        cookie_index = (long)h;
                        saved_cookie = headers.items[h].value;
                        {
                            StrBuf combined;
                            memset(&combined, 0, sizeof combined);
                            freya_http_buf_append_text(
                                &combined, saved_cookie);
                            freya_http_buf_append_text(&combined,
                                                       "; ");
                            freya_http_buf_append_text(
                                &combined, cookie_value);
                            headers.items[h].value =
                                combined.failed ? NULL
                                                : combined.data;
                        }
                        break;
                    }
                }
                if (cookie_index < 0) {
                    HttpHeader header;
                    header.name = freya_http_dup_text("Cookie");
                    header.value = cookie_value;
                    cookie_value = NULL;
                    if (header.name == NULL ||
                        headers.count == headers.capacity) {
                        size_t next = headers.capacity == 0
                                          ? 8
                                          : headers.capacity * 2;
                        HttpHeader *grown = (HttpHeader *)realloc(
                            headers.items,
                            next * sizeof *grown);
                        if (grown == NULL) {
                            free(header.name);
                            free(header.value);
                            freya_http_url_free(&url);
                            result->error = freya_http_dup_error(
                                "out of memory");
                            goto done;
                        }
                        headers.items = grown;
                        headers.capacity = next;
                    }
                    cookie_index = (long)headers.count;
                    headers.items[headers.count++] = header;
                }
            }
            fetch_once(request, &timing, &url, method, &headers,
                       body, body_length, &hop);
            if (cookie_index >= 0) {
                if (saved_cookie != NULL) {
                    free(headers.items[cookie_index].value);
                    headers.items[cookie_index].value =
                        saved_cookie;
                } else {
                    free(headers.items[cookie_index].name);
                    free(headers.items[cookie_index].value);
                    memmove(&headers.items[cookie_index],
                            &headers.items[cookie_index + 1],
                            (headers.count -
                             (size_t)cookie_index - 1) *
                                sizeof *headers.items);
                    headers.count--;
                }
            }
            free(cookie_value);
        }
        if (hop.result.error != NULL) {
            freya_http_url_free(&url);
            result->error = hop.result.error;
            hop.result.error = NULL;
            freya_http_hop_free(&hop);
            goto done;
        }
        if (!freya_http_text_equal_ci(method, "HEAD") &&
            hop.status != 204 && hop.status != 304 &&
            !freya_http_decode_body(hop.result.headers,
                                    hop.result.header_count,
                                    accepted_mask, &hop.result.body,
                                    &hop.result.body_length,
                                    &error)) {
            freya_http_url_free(&url);
            result->error = freya_http_dup_error(error);
            freya_http_hop_free(&hop);
            goto done;
        }
        if (jar != NULL) {
            freya_http_cookie_jar_store_response(
                jar, &url, hop.result.headers,
                hop.result.header_count);
        }
        if (!status_is_redirect(hop.status) ||
            hop.location == NULL || request->max_redirects == 0) {
            /* Final response. max_redirects == 0 is the
               explicit do-not-follow policy: the 3xx body is
               returned like any other. */
            freya_http_url_free(&url);
            result->status = hop.result.status;
            result->headers = hop.result.headers;
            result->header_count = hop.result.header_count;
            result->body = hop.result.body;
            result->body_length = hop.result.body_length;
            if (jar != NULL) {
                result->cookies = freya_http_cookie_jar_entries(
                    jar, &result->cookie_count);
            }
            result->version = hop.result.version;
            hop.result.cookies = NULL;
            hop.result.cookie_count = 0;
            hop.result.version = NULL;
            hop.result.headers = NULL;
            hop.result.header_count = 0;
            hop.result.body = NULL;
            freya_http_hop_free(&hop);
            goto done;
        }
        if (followed >= request->max_redirects) {
            StrBuf message;
            freya_http_url_free(&url);
            freya_http_hop_free(&hop);
            memset(&message, 0, sizeof message);
            freya_http_buf_append_text(&message, "too many redirects (max ");
            freya_http_buf_append_int(&message, request->max_redirects);
            freya_http_buf_append_text(&message, ")");
            result->error = message.failed
                                ? freya_http_dup_error("out of memory")
                                : message.data;
            goto done;
        }
        {
            char *next_text =
                freya_http_resolve_location(&url, hop.location, &error);
            FreyaUrl next;
            int rewrite_to_get = 0;
            if (next_text == NULL) {
                freya_http_url_free(&url);
                freya_http_hop_free(&hop);
                result->error = freya_http_dup_error(error);
                goto done;
            }
            if (!freya_http_parse_url(next_text, &next, &error)) {
                free(next_text);
                freya_http_url_free(&url);
                freya_http_hop_free(&hop);
                result->error = freya_http_dup_error(error);
                goto done;
            }
            if (url.is_https && !next.is_https &&
                !request->allow_https_downgrade) {
                free(next_text);
                freya_http_url_free(&next);
                freya_http_url_free(&url);
                freya_http_hop_free(&hop);
                result->error = freya_http_dup_error(
                    "redirect from https to http is rejected; "
                    "pass allow_https_downgrade to opt in");
                goto done;
            }
            if (!freya_http_same_origin(&url, &next)) {
                freya_http_headers_remove_if(&headers, freya_http_header_is_sensitive);
            }
            /* Method rewrite, RFC 9110 section 15.4: 303
               turns any method except HEAD into GET; 301 and
               302 turn POST into GET (the historical user
               agent behavior the RFC permits); 307 and 308
               preserve method and body exactly. A rewrite
               drops the body and its Content-* headers. */
            if (hop.status == 303 &&
                !freya_http_text_equal_ci(method, "HEAD")) {
                rewrite_to_get = 1;
            } else if ((hop.status == 301 || hop.status == 302) &&
                       freya_http_text_equal_ci(method, "POST")) {
                rewrite_to_get = 1;
            }
            if (rewrite_to_get) {
                char *get = freya_http_dup_text("GET");
                if (get == NULL) {
                    free(next_text);
                    freya_http_url_free(&next);
                    freya_http_url_free(&url);
                    freya_http_hop_free(&hop);
                    result->error = freya_http_dup_error("out of memory");
                    goto done;
                }
                free(method);
                method = get;
                body_length = 0;
                body[0] = '\0';
                freya_http_headers_remove_if(&headers, freya_http_header_is_content);
            }
            free(current_url);
            current_url = next_text;
            freya_http_url_free(&next);
            freya_http_url_free(&url);
            freya_http_hop_free(&hop);
            followed++;
        }
    }
done:
    freya_http_cookie_jar_free(jar);
    {
        size_t vi;
        for (vi = 0; vi < visited_count; vi++) {
            free(visited[vi]);
        }
        free(visited);
    }
    free(current_url);
    free(method);
    free(body);
    freya_http_headers_free(&headers);
    if (result->body == NULL && result->error == NULL) {
        result->error = freya_http_dup_error("out of memory");
    }
}

void freya_vm_http_get_url(const char *url_text, const char *ca_pem,
                           FreyaHttpResult *result) {
    FreyaHttpRequest request;
    memset(&request, 0, sizeof request);
    request.method = (char *)"GET";
    request.url = (char *)url_text;
    request.body = (char *)"";
    request.max_redirects = 0;
    request.ca_pem = (char *)ca_pem;
    request.http_version = FREYA_HTTP_VERSION_AUTO;
    request.accept_encoding = (char *)"gzip, deflate, br";
    /* A CA bundle with a plain http URL is an error on this
       legacy surface, exactly as before; http_request is the
       surface where a bundle may apply to a later https
       hop. */
    if (ca_pem != NULL && ca_pem[0] != '\0') {
        FreyaUrl url;
        const char *error = NULL;
        if (!freya_http_parse_url(url_text, &url, &error)) {
            memset(result, 0, sizeof *result);
            result->error = freya_http_dup_error(error);
            return;
        }
        if (!url.is_https) {
            freya_http_url_free(&url);
            memset(result, 0, sizeof *result);
            result->error =
                freya_http_dup_error("a CA bundle only applies to https:// "
                          "URLs");
            return;
        }
        freya_http_url_free(&url);
    }
    freya_vm_http_request(&request, result);
}

/* ---------------------------------------------------------------- */
/* Freya value conversion and std dispatch                          */

void freya_http_request_free(FreyaHttpRequest *request) {
    size_t i;
    free(request->method);
    free(request->url);
    for (i = 0; i < request->header_count; i++) {
        free(request->headers[i]);
    }
    free(request->headers);
    free(request->body);
    free(request->ca_pem);
    free(request->proxy_url);
    free(request->proxy_username);
    free(request->proxy_password);
    free(request->accept_encoding);
    free(request->client_cert_pem);
    free(request->client_key_pem);
    for (i = 0; i < request->cookie_jar_count; i++) {
        free(request->cookie_jar[i]);
    }
    free(request->cookie_jar);
    memset(request, 0, sizeof *request);
}

/* Argument order, shared by https.request and
   https.request_async and documented in
   docs/stdlib/https.md:
     0 method, 1 url, 2 headers (string[]), 3 body,
     4 max_redirects, 5 allow_https_downgrade, 6 ca_pem,
     7 proxy_url, 8 proxy_username, 9 proxy_password,
     10 use_env_proxy, 11 connect_timeout_ms,
     12 read_timeout_ms, 13 total_timeout_ms,
     14 http_version ("auto", "1.1", or "2"),
     15 accept_encoding, 16 client_cert_pem,
     17 client_key_pem, 18 use_cookie_jar,
     19 cookie_jar (string[]), 20 allow_ntlm_proxy_auth. */
#define FREYA_HTTP_REQUEST_ARGC 21

static int copy_string_array(FreyaValue value, char ***out,
                             size_t *count_out,
                             const char **error_out) {
    size_t i;
    *out = NULL;
    *count_out = 0;
    if (value.kind != FREYA_TYPE_ARRAY) {
        *error_out = "http_request argument is not valid text";
        return 0;
    }
    *count_out = value.array->length;
    if (*count_out == 0) {
        return 1;
    }
    *out = (char **)calloc(*count_out, sizeof **out);
    if (*out == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    for (i = 0; i < *count_out; i++) {
        (*out)[i] = freya_net_string_copy(value.array->items[i]);
        if ((*out)[i] == NULL) {
            *error_out = "http_request argument is not valid text";
            return 0;
        }
    }
    return 1;
}

int freya_http_request_from_values(FreyaValue *args, size_t argc,
                                   FreyaHttpRequest *out,
                                   const char **error_out) {
    char *version = NULL;
    memset(out, 0, sizeof *out);
    *error_out = NULL;
    if (argc != FREYA_HTTP_REQUEST_ARGC) {
        *error_out = "http_request argument count is invalid";
        return 0;
    }
    out->method = freya_net_string_copy(args[0]);
    out->url = freya_net_string_copy(args[1]);
    if (!copy_string_array(args[2], &out->headers,
                           &out->header_count, error_out)) {
        goto fail;
    }
    if (args[3].kind == FREYA_TYPE_STRING) {
        /* The body is bytes: embedded NULs are data here,
           unlike every other field. */
        out->body = freya_http_copy_range(args[3].string->data,
                               args[3].string->length);
        out->body_length = args[3].string->length;
    }
    out->max_redirects = args[4].int_value;
    out->allow_https_downgrade = args[5].bool_value;
    out->ca_pem = freya_net_string_copy(args[6]);
    out->proxy_url = freya_net_string_copy(args[7]);
    out->proxy_username = freya_net_string_copy(args[8]);
    out->proxy_password = freya_net_string_copy(args[9]);
    out->use_env_proxy = args[10].bool_value;
    out->connect_timeout_ms = args[11].int_value;
    out->read_timeout_ms = args[12].int_value;
    out->total_timeout_ms = args[13].int_value;
    version = freya_net_string_copy(args[14]);
    out->accept_encoding = freya_net_string_copy(args[15]);
    out->client_cert_pem = freya_net_string_copy(args[16]);
    out->client_key_pem = freya_net_string_copy(args[17]);
    out->use_cookie_jar = args[18].bool_value;
    if (!copy_string_array(args[19], &out->cookie_jar,
                           &out->cookie_jar_count, error_out)) {
        goto fail;
    }
    out->allow_ntlm_proxy_auth = args[20].bool_value;
    if (out->method == NULL || out->url == NULL ||
        out->body == NULL || out->ca_pem == NULL ||
        out->proxy_url == NULL || out->proxy_username == NULL ||
        out->proxy_password == NULL || version == NULL ||
        out->accept_encoding == NULL ||
        out->client_cert_pem == NULL ||
        out->client_key_pem == NULL) {
        *error_out = "http_request argument is not valid text";
        goto fail;
    }
    if (strcmp(version, "auto") == 0 || version[0] == '\0') {
        out->http_version = FREYA_HTTP_VERSION_AUTO;
    } else if (strcmp(version, "1.1") == 0) {
        out->http_version = FREYA_HTTP_VERSION_11;
    } else if (strcmp(version, "2") == 0) {
        out->http_version = FREYA_HTTP_VERSION_2;
    } else {
        *error_out = "http_version must be \"auto\", \"1.1\", "
                     "or \"2\"";
        goto fail;
    }
    free(version);
    return 1;
fail:
    free(version);
    freya_http_request_free(out);
    return 0;
}

FreyaValue freya_http_result_value(FreyaVm *vm, size_t enum_index,
                                   FreyaHttpResult *result,
                                   int full) {
    FreyaValue value;
    if (result->error != NULL) {
        value = freya_net_err(vm, enum_index, result->error);
        freya_http_result_free(result);
        return value;
    }
    if (!full) {
        value = freya_vm_result_value(
            vm, enum_index, 1,
            freya_value_string(result->body, result->body_length));
        freya_http_result_free(result);
        return value;
    }
    {
        /* Ok((status, headers, body, cookies, version)):
           headers are "Name: value" lines in wire order,
           cookies the updated jar entries, version the
           negotiated protocol. */
        FreyaValue tuple = freya_value_tuple(5);
        FreyaValue headers =
            freya_value_array(result->header_count);
        FreyaValue cookies =
            freya_value_array(result->cookie_count);
        size_t i;
        for (i = 0; i < result->header_count; i++) {
            headers.array->items[i] = freya_value_string(
                result->headers[i], strlen(result->headers[i]));
        }
        for (i = 0; i < result->cookie_count; i++) {
            cookies.array->items[i] = freya_value_string(
                result->cookies[i], strlen(result->cookies[i]));
        }
        tuple.tuple_fields[0] = freya_value_int(result->status);
        tuple.tuple_fields[1] = headers;
        tuple.tuple_fields[2] =
            freya_value_string(result->body, result->body_length);
        tuple.tuple_fields[3] = cookies;
        tuple.tuple_fields[4] = freya_value_string(
            result->version == NULL ? "HTTP/1.1" : result->version,
            strlen(result->version == NULL ? "HTTP/1.1"
                                           : result->version));
        value = freya_vm_result_value(vm, enum_index, 1, tuple);
        freya_http_result_free(result);
        return value;
    }
}

FreyaValue freya_vm_http_call(FreyaVm *vm, FreyaStdFn id,
                              size_t argc, size_t enum_index,
                              FreyaValue *args, FreyaSpan span) {
    size_t i;
    (void)span;
    if (id == FREYA_STD_HTTP_REQUEST ||
        id == FREYA_STD_HTTP_REQUEST_FULL) {
        FreyaHttpRequest request;
        FreyaHttpResult result;
        const char *error = NULL;
        int converted =
            freya_http_request_from_values(args, argc, &request,
                                          &error);
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        if (!converted) {
            return freya_net_err(vm, enum_index, error);
        }
        freya_vm_http_request(&request, &result);
        freya_http_request_free(&request);
        return freya_http_result_value(
            vm, enum_index, &result,
            id == FREYA_STD_HTTP_REQUEST_FULL);
    }
    {
        char *url = freya_net_string_copy(args[0]);
        char *ca = id == FREYA_STD_HTTPS_GET_CA
                       ? freya_net_string_copy(args[1])
                       : NULL;
        FreyaHttpResult result;
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        if (url == NULL ||
            (id == FREYA_STD_HTTPS_GET_CA && ca == NULL)) {
            free(url);
            free(ca);
            return freya_net_err(vm, enum_index,
                                 "URL is not valid text");
        }
        if (id != FREYA_STD_HTTP_GET &&
            !freya_http_range_equal_ci(url, strlen(url) < 8 ? strlen(url) : 8,
                            "https://")) {
            free(url);
            free(ca);
            return freya_net_err(
                vm, enum_index,
                "https_get requires an https:// URL; use "
                "https.get_any_scheme for plain HTTP");
        }
        freya_vm_http_get_url(url, ca, &result);
        free(url);
        free(ca);
        return freya_http_result_value(vm, enum_index, &result, 0);
    }
}
