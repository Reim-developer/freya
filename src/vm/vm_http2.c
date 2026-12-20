#define _POSIX_C_SOURCE 200809L

#include "vm/http_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
/* nghttp2.h uses ssize_t, which MSVC does not provide. */
#include <stddef.h>
typedef ptrdiff_t ssize_t;
#endif
#include <nghttp2/nghttp2.h>

/* HTTP/2 client over nghttp2: framing, HPACK, flow control,
 * and stream state are the library's, never hand-rolled.
 * This file adapts nghttp2 to the hop transport (a plain or
 * tunneled Conn, optionally under origin TLS) and to the
 * HopResult shape the redirect, cookie, and encoding layers
 * already consume, so HTTP/2 and HTTP/1.1 hops behave the
 * same above the transport.
 *
 * Invariants: one stream per connection (Connection: close
 * semantics like the HTTP/1.1 path), response headers capped
 * like HTTP/1.1, body capped at the response limit, and
 * connection-specific headers never forwarded, per RFC 9113
 * section 8.2.2. */

typedef struct {
    Conn *conn;
    FreyaHttpTls *origin_tls;
    HopResult *hop;
    int32_t stream_id;
    int stream_closed;
    uint32_t stream_error;
    int failed;
} Http2State;

static ssize_t h2_send(nghttp2_session *session,
                       const uint8_t *data, size_t length,
                       int flags, void *user_data) {
    Http2State *state = (Http2State *)user_data;
    int sent;
    (void)session;
    (void)flags;
    sent = state->origin_tls != NULL
               ? freya_http_tls_send_some(state->origin_tls,
                                          (const char *)data,
                                          length)
               : freya_http_conn_send_some(state->conn,
                                           (const char *)data,
                                           length);
    if (sent == -2) {
        return NGHTTP2_ERR_WOULDBLOCK;
    }
    if (sent < 0) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    return sent;
}

static ssize_t h2_recv(nghttp2_session *session, uint8_t *data,
                       size_t length, int flags, void *user_data) {
    Http2State *state = (Http2State *)user_data;
    int got;
    (void)session;
    (void)flags;
    got = state->origin_tls != NULL
              ? freya_http_tls_recv_some(state->origin_tls,
                                         (char *)data, length)
              : freya_http_conn_recv_some(state->conn,
                                          (char *)data, length);
    if (got == -2) {
        return NGHTTP2_ERR_WOULDBLOCK;
    }
    if (got < 0) {
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    if (got == 0) {
        return NGHTTP2_ERR_EOF;
    }
    return got;
}

static int h2_on_header(nghttp2_session *session,
                        const nghttp2_frame *frame,
                        const uint8_t *name, size_t name_length,
                        const uint8_t *value, size_t value_length,
                        uint8_t flags, void *user_data) {
    Http2State *state = (Http2State *)user_data;
    HopResult *hop = state->hop;
    (void)session;
    (void)flags;
    if (frame->hd.type != NGHTTP2_HEADERS ||
        frame->hd.stream_id != state->stream_id) {
        return 0;
    }
    if (name_length == 7 && memcmp(name, ":status", 7) == 0) {
        char text[8];
        size_t take = value_length < sizeof text - 1
                          ? value_length
                          : sizeof text - 1;
        memcpy(text, value, take);
        text[take] = '\0';
        hop->status = atoi(text);
        hop->result.status = hop->status;
        return 0;
    }
    if (name_length > 0 && name[0] == ':') {
        return 0; /* other pseudo-headers are not surfaced */
    }
    if (hop->result.header_count >= 1024) {
        state->failed = 1;
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    {
        char *rendered =
            (char *)malloc(name_length + 2 + value_length + 1);
        char **grown;
        if (rendered == NULL) {
            state->failed = 1;
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        memcpy(rendered, name, name_length);
        rendered[name_length] = ':';
        rendered[name_length + 1] = ' ';
        memcpy(rendered + name_length + 2, value, value_length);
        rendered[name_length + 2 + value_length] = '\0';
        grown = (char **)realloc(
            hop->result.headers,
            (hop->result.header_count + 1) * sizeof *grown);
        if (grown == NULL) {
            free(rendered);
            state->failed = 1;
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        hop->result.headers = grown;
        hop->result.headers[hop->result.header_count++] = rendered;
    }
    if (freya_http_range_equal_ci((const char *)name, name_length,
                                  "location") &&
        hop->location == NULL && value_length > 0) {
        hop->location =
            freya_http_copy_range((const char *)value, value_length);
    }
    if (freya_http_range_equal_ci((const char *)name, name_length,
                                  "proxy-authenticate") &&
        hop->proxy_authenticate == NULL) {
        hop->proxy_authenticate =
            freya_http_copy_range((const char *)value, value_length);
    }
    return 0;
}

static int h2_on_data(nghttp2_session *session, uint8_t flags,
                      int32_t stream_id, const uint8_t *data,
                      size_t length, void *user_data) {
    Http2State *state = (Http2State *)user_data;
    HopResult *hop = state->hop;
    (void)session;
    (void)flags;
    if (stream_id != state->stream_id) {
        return 0;
    }
    if (hop->result.body_length + length >
        FREYA_HTTP_RESPONSE_LIMIT) {
        state->failed = 1;
        return NGHTTP2_ERR_CALLBACK_FAILURE;
    }
    {
        char *grown = (char *)realloc(
            hop->result.body,
            hop->result.body_length + length + 1);
        if (grown == NULL) {
            state->failed = 1;
            return NGHTTP2_ERR_CALLBACK_FAILURE;
        }
        hop->result.body = grown;
        memcpy(hop->result.body + hop->result.body_length, data,
               length);
        hop->result.body_length += length;
        hop->result.body[hop->result.body_length] = '\0';
    }
    return 0;
}

static int h2_on_stream_close(nghttp2_session *session,
                              int32_t stream_id,
                              uint32_t error_code,
                              void *user_data) {
    Http2State *state = (Http2State *)user_data;
    (void)session;
    if (stream_id == state->stream_id) {
        state->stream_closed = 1;
        state->stream_error = error_code;
    }
    return 0;
}

typedef struct {
    const char *body;
    size_t length;
    size_t at;
} BodySource;

static ssize_t h2_read_body(nghttp2_session *session,
                            int32_t stream_id, uint8_t *data,
                            size_t length, uint32_t *flags,
                            nghttp2_data_source *source,
                            void *user_data) {
    BodySource *body = (BodySource *)source->ptr;
    size_t remaining = body->length - body->at;
    size_t take = remaining < length ? remaining : length;
    (void)session;
    (void)stream_id;
    (void)user_data;
    memcpy(data, body->body + body->at, take);
    body->at += take;
    if (body->at >= body->length) {
        *flags |= NGHTTP2_DATA_FLAG_EOF;
    }
    return (ssize_t)take;
}

static int header_is_connection_specific(const char *name) {
    return freya_http_text_equal_ci(name, "connection") ||
           freya_http_text_equal_ci(name, "keep-alive") ||
           freya_http_text_equal_ci(name, "proxy-connection") ||
           freya_http_text_equal_ci(name, "transfer-encoding") ||
           freya_http_text_equal_ci(name, "upgrade") ||
           freya_http_text_equal_ci(name, "host") ||
           freya_http_text_equal_ci(name, "content-length");
}

void freya_http2_fetch(Conn *conn, FreyaHttpTls *origin_tls,
                       const FreyaHttpRequest *request,
                       const FreyaUrl *url, const char *method,
                       const HeaderList *headers, const char *body,
                       size_t body_length, HopResult *hop) {
    Http2State state;
    nghttp2_session_callbacks *callbacks = NULL;
    nghttp2_session *session = NULL;
    nghttp2_nv *nva = NULL;
    char **owned = NULL; /* lowercased names and rendered values */
    size_t owned_count = 0;
    size_t nv_count = 0;
    size_t nv_capacity = 0;
    BodySource source;
    nghttp2_data_provider provider;
    StrBuf authority;
    int code;
    size_t i;

    memset(hop, 0, sizeof *hop);
    memset(&state, 0, sizeof state);
    state.conn = conn;
    state.origin_tls = origin_tls;
    state.hop = hop;
    hop->result.version = freya_http_dup_text("HTTP/2");
    if (hop->result.version == NULL) {
        hop->result.error = freya_http_dup_error("out of memory");
        return;
    }

    if (nghttp2_session_callbacks_new(&callbacks) != 0) {
        hop->result.error =
            freya_http_dup_error("http/2 session setup failed");
        return;
    }
    nghttp2_session_callbacks_set_send_callback(callbacks, h2_send);
    nghttp2_session_callbacks_set_recv_callback(callbacks, h2_recv);
    nghttp2_session_callbacks_set_on_header_callback(callbacks,
                                                     h2_on_header);
    nghttp2_session_callbacks_set_on_data_chunk_recv_callback(
        callbacks, h2_on_data);
    nghttp2_session_callbacks_set_on_stream_close_callback(
        callbacks, h2_on_stream_close);
    code = nghttp2_session_client_new3(&session, callbacks, &state,
                                       NULL, NULL);
    nghttp2_session_callbacks_del(callbacks);
    if (code != 0) {
        hop->result.error =
            freya_http_dup_error("http/2 session setup failed");
        return;
    }

    /* Request header list. Owned strings live until the
       session is deleted; nghttp2 copies what it queues. */
#define H2_PUSH_NV(name_text, value_text)                              \
    do {                                                               \
        if (nv_count == nv_capacity) {                                 \
            size_t next = nv_capacity == 0 ? 16 : nv_capacity * 2;     \
            nghttp2_nv *nv_grown = (nghttp2_nv *)realloc(              \
                nva, next * sizeof *nv_grown);                         \
            if (nv_grown == NULL) {                                    \
                goto oom;                                              \
            }                                                          \
            nva = nv_grown;                                            \
            nv_capacity = next;                                        \
        }                                                              \
        nva[nv_count].name = (uint8_t *)(name_text);                   \
        nva[nv_count].value = (uint8_t *)(value_text);                 \
        nva[nv_count].namelen = strlen(name_text);                     \
        nva[nv_count].valuelen = strlen(value_text);                   \
        nva[nv_count].flags = NGHTTP2_NV_FLAG_NONE;                    \
        nv_count++;                                                    \
    } while (0)

    memset(&authority, 0, sizeof authority);
    if (url->host_is_ipv6) {
        freya_http_buf_append_text(&authority, "[");
    }
    freya_http_buf_append_text(&authority, url->host);
    if (url->host_is_ipv6) {
        freya_http_buf_append_text(&authority, "]");
    }
    if (url->port_explicit) {
        freya_http_buf_append_text(&authority, ":");
        freya_http_buf_append_int(&authority, url->port);
    }
    if (authority.failed) {
        free(authority.data);
        goto oom;
    }
    H2_PUSH_NV(":method", method);
    H2_PUSH_NV(":scheme", url->is_https ? "https" : "http");
    H2_PUSH_NV(":authority", authority.data);
    H2_PUSH_NV(":path", url->path);
    if (!freya_http_headers_has(headers, "accept")) {
        H2_PUSH_NV("accept", "*/*");
    }
    if (request->accept_encoding != NULL &&
        request->accept_encoding[0] != '\0' &&
        !freya_http_headers_has(headers, "accept-encoding")) {
        H2_PUSH_NV("accept-encoding", request->accept_encoding);
    }
    for (i = 0; i < headers->count; i++) {
        const char *name = headers->items[i].name;
        char *lower;
        size_t j;
        char **grown;
        if (header_is_connection_specific(name)) {
            continue;
        }
        if (freya_http_text_equal_ci(name, "te") &&
            !freya_http_text_equal_ci(headers->items[i].value,
                                      "trailers")) {
            continue;
        }
        lower = freya_http_dup_text(name);
        if (lower == NULL) {
            goto oom;
        }
        for (j = 0; lower[j] != '\0'; j++) {
            lower[j] = (char)tolower((unsigned char)lower[j]);
        }
        grown = (char **)realloc(owned,
                                 (owned_count + 1) * sizeof *grown);
        if (grown == NULL) {
            free(lower);
            goto oom;
        }
        owned = grown;
        owned[owned_count++] = lower;
        H2_PUSH_NV(lower, headers->items[i].value);
    }
    if (body_length > 0 ||
        freya_http_text_equal_ci(method, "POST") ||
        freya_http_text_equal_ci(method, "PUT") ||
        freya_http_text_equal_ci(method, "PATCH")) {
        char *length_text = (char *)malloc(32);
        char **grown;
        if (length_text == NULL) {
            goto oom;
        }
        snprintf(length_text, 32, "%zu", body_length);
        grown = (char **)realloc(owned,
                                 (owned_count + 1) * sizeof *grown);
        if (grown == NULL) {
            free(length_text);
            goto oom;
        }
        owned = grown;
        owned[owned_count++] = length_text;
        H2_PUSH_NV("content-length", length_text);
    }
    {
        static const nghttp2_settings_entry settings[] = {
            {NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE, 1024 * 1024},
            {NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, 1},
        };
        code = nghttp2_submit_settings(session, NGHTTP2_FLAG_NONE,
                                       settings, 2);
        if (code != 0) {
            goto protocol_error;
        }
    }
    source.body = body;
    source.length = body_length;
    source.at = 0;
    provider.source.ptr = &source;
    provider.read_callback = h2_read_body;
    state.stream_id = nghttp2_submit_request(
        session, NULL, nva, nv_count,
        body_length > 0 ? &provider : NULL, NULL);
    if (state.stream_id < 0) {
        code = state.stream_id;
        goto protocol_error;
    }
    /* Nonblocking interleave: nghttp2 send and recv each run
       until would-block, then the socket wait is bounded by
       the read inactivity timeout and the total deadline,
       whichever expires first. A blocking transport would
       deadlock here, each side waiting for the other. */
    if (!freya_net_set_nonblocking(conn->sock, 1)) {
        hop->result.error =
            freya_http_dup_error("http/2 transport failed");
        goto done;
    }
    conn->nonblocking = 1;
    while (!state.stream_closed) {
        int64_t wait_ms;
        int ready;
        code = nghttp2_session_send(session);
        if (code != 0 && !state.stream_closed) {
            goto transport_error;
        }
        if (state.stream_closed) {
            break;
        }
        code = nghttp2_session_recv(session);
        /* A peer that closes right after the final DATA frame
           surfaces EOF from the same recv call that closed
           the stream; the response is already complete. */
        if (code != 0 && !state.stream_closed) {
            goto transport_error;
        }
        if (state.stream_closed) {
            break;
        }
        if (!nghttp2_session_want_read(session) &&
            !nghttp2_session_want_write(session)) {
            break;
        }
        wait_ms = conn->timing.read_timeout_ms;
        if (conn->timing.deadline_ms > 0) {
            int64_t left =
                conn->timing.deadline_ms - freya_net_now_ms();
            if (left <= 0) {
                conn->timed_out = 2;
                goto transport_error;
            }
            if (left < wait_ms) {
                wait_ms = left;
            }
        }
        ready = freya_net_wait(
            conn->sock,
            nghttp2_session_want_write(session) &&
                !nghttp2_session_want_read(session),
            wait_ms);
        if (ready == 0) {
            conn->timed_out =
                conn->timing.deadline_ms > 0 &&
                        freya_net_now_ms() >=
                            conn->timing.deadline_ms
                    ? 2
                    : 1;
            goto transport_error;
        }
        if (ready < 0) {
            goto transport_error;
        }
    }
    conn->nonblocking = 0;
    freya_net_set_nonblocking(conn->sock, 0);
    if (state.stream_error != NGHTTP2_NO_ERROR) {
        hop->result.error = freya_http_dup_error(
            "http/2 stream was reset by the server");
        goto done;
    }
    if (hop->status == 0) {
        hop->result.error = freya_http_dup_error(
            conn->timed_out != 0
                ? freya_http_timeout_message(conn->timed_out)
                : "http/2 response had no status");
        goto done;
    }
    if (hop->result.body == NULL) {
        hop->result.body = freya_http_copy_range("", 0);
        if (hop->result.body == NULL) {
            hop->result.error =
                freya_http_dup_error("out of memory");
        }
    }
    goto done;

transport_error:
    if (conn->timed_out != 0) {
        hop->result.error = freya_http_dup_error(
            freya_http_timeout_message(conn->timed_out));
    } else if (state.failed) {
        hop->result.error =
            freya_http_dup_error("http/2 response is too large");
    } else {
        hop->result.error =
            freya_http_dup_error("http/2 transport failed");
    }
    goto done;
protocol_error:
    hop->result.error =
        freya_http_dup_error("http/2 protocol error");
    goto done;
oom:
    hop->result.error = freya_http_dup_error("out of memory");
done:
    if (conn->nonblocking) {
        conn->nonblocking = 0;
        freya_net_set_nonblocking(conn->sock, 0);
    }
    if (hop->result.error != NULL) {
        free(hop->result.body);
        hop->result.body = NULL;
        hop->result.body_length = 0;
    }
    nghttp2_session_del(session);
    free(nva);
    for (i = 0; i < owned_count; i++) {
        free(owned[i]);
    }
    free(owned);
    free(authority.data);
#undef H2_PUSH_NV
}
