#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* Framed responses: reading one response by its framing
 * (Content-Length or chunked) without consuming the next
 * response on the connection, which the NTLM handshake and
 * plain-proxy authentication legs require. */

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

int freya_http_challenge_is_scheme(const char *challenge,
                               const char *scheme) {
    size_t length = strlen(scheme);
    return challenge != NULL &&
           freya_http_range_equal_ci(challenge, length, scheme) &&
           (challenge[length] == '\0' ||
            challenge[length] == ' ' ||
            challenge[length] == '\t');
}

/* Incremental chunked-frame scan state, carried across
   recvs. Reparsing the accumulated body from the start
   after every recv made a drip-fed chunked response
   quadratic in its length; the state resumes at the
   incomplete unit instead. The body buffer only appends,
   so offsets stay valid across its growth. */
typedef struct {
    size_t at;     /* start of the incomplete unit */
    size_t resume; /* next unscanned byte in a size or
                      trailer line, so a drip-fed long
                      chunk extension or trailer is not
                      rescanned after every recv */
    size_t chunk_size; /* size line accumulator, then the
                          data stage length */
    int stage;         /* 0 size line, 1 data, 2 trailers */
    int saw_digit;     /* size line has a hex digit */
    int in_extension;  /* size line past the digits */
} ChunkedScan;

/* Parses a chunked body frame in data[0..length), resuming
   from scan. Returns 1 and the consumed length when the
   terminal chunk and its trailers are complete, 0 when
   more bytes could complete it, and -1 when it is
   malformed. */
static int chunked_frame_length(const char *data, size_t length,
                                size_t *consumed_out,
                                ChunkedScan *scan) {
    size_t at = scan->at;
    for (;;) {
        size_t chunk_size;
        if (scan->stage == 2) {
            /* Trailer lines until an empty line. */
            for (;;) {
                size_t line_start = at;
                at = scan->resume;
                while (at < length && data[at] != '\n') {
                    at++;
                }
                if (at >= length) {
                    scan->at = line_start;
                    scan->resume = at;
                    return 0;
                }
                at++;
                if (at - line_start <= 2) {
                    *consumed_out = at;
                    return 1;
                }
                scan->at = at;
                scan->resume = at;
            }
        }
        if (scan->stage == 1) {
            chunk_size = scan->chunk_size;
        } else {
            at = scan->resume;
            chunk_size = scan->chunk_size;
            if (!scan->in_extension) {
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
                    if (chunk_size >
                        FREYA_HTTP_RESPONSE_LIMIT) {
                        return -1;
                    }
                    scan->saw_digit = 1;
                    at++;
                }
                if (at >= length) {
                    scan->resume = at;
                    scan->chunk_size = chunk_size;
                    return 0;
                }
                if (!scan->saw_digit) {
                    return -1;
                }
                scan->in_extension = 1;
            }
            while (at < length && data[at] != '\n') {
                at++;
            }
            if (at >= length) {
                scan->resume = at;
                scan->chunk_size = chunk_size;
                return 0;
            }
            at++;
            scan->saw_digit = 0;
            scan->in_extension = 0;
            if (chunk_size == 0) {
                scan->stage = 2;
                scan->at = at;
                scan->resume = at;
                scan->chunk_size = 0;
                continue;
            }
            scan->stage = 1;
            scan->at = at;
            scan->resume = at;
            scan->chunk_size = chunk_size;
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
        } else if (at >= length ||
                   (data[at] == '\r' && at + 1 >= length)) {
            /* The CRLF after the chunk data may itself be
               split across recvs; a lone trailing CR is
               incomplete, not malformed. */
            return 0;
        } else {
            return -1;
        }
        scan->stage = 0;
        scan->at = at;
        scan->resume = at;
        scan->chunk_size = 0;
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
void freya_http_read_framed_response(Conn *conn, const char *method,
                                 HopResult *hop, int *closed_out) {
    int interim = 0;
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
        ChunkedScan chunked_scan;
        memset(&chunked_scan, 0, sizeof chunked_scan);
        long long content_length = -1;
        if (!freya_http_conn_read_headers(conn, &block, &block_length)) {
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
            if (++interim > FREYA_HTTP_MAX_INTERIM_RESPONSES) {
                hop->result.error = freya_http_dup_error(
                    "too many interim responses");
                return;
            }
            continue;
        }
        if (freya_http_find_header(block, block + block_length - 4,
                        "transfer-encoding", &value,
                        &value_length) &&
            freya_http_value_contains_token(value, value_length, "chunked")) {
            chunked = 1;
        } else if (freya_http_find_header(block, block + block_length - 4,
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
        if (freya_http_find_header(block, block + block_length - 4,
                        "connection", &value, &value_length) &&
            freya_http_value_contains_token(value, value_length, "close")) {
            close_framed = 1;
        }
        if (memcmp(block, "HTTP/1.0", 8) == 0 &&
            !(freya_http_find_header(block, block + block_length - 4,
                          "connection", &value, &value_length) &&
              freya_http_value_contains_token(value, value_length,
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
                    &consumed, &chunked_scan);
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

void freya_http_fetch_framed(Conn *conn,
                         const FreyaHttpRequest *request,
                         const FreyaUrl *url, const char *method,
                         const HeaderList *headers,
                         const char *body, size_t body_length,
                         const ProxyChoice *proxy,
                         const char *auth_value, int keep_alive,
                         HopResult *hop, int *closed_out) {
    size_t request_length = 0;
    char *request_text = freya_http_build_request(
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
    freya_http_read_framed_response(conn, method, hop, closed_out);
}

/* Runs the NTLM Type 1 and Type 3 legs on the connection
   that answered 407 with a bare NTLM challenge, replacing
   hop with the final response. */
void freya_http_plain_proxy_ntlm(Conn *conn,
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
    freya_http_fetch_framed(conn, request, url, method, headers, body,
                 body_length, proxy, auth_value, 1, hop,
                 &leg_closed);
    free(auth_value);
    if (hop->result.error != NULL || hop->status != 407) {
        freya_http_ntlm_handshake_free(&handshake);
        return;
    }
    if (!freya_http_challenge_is_scheme(hop->proxy_authenticate, "NTLM") ||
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
    freya_http_fetch_framed(conn, request, url, method, headers, body,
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

