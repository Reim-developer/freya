#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* Connection layer: the Conn send/recv surface, opening a
 * hop connection (direct, plain proxy, CONNECT and SOCKS
 * tunnels, proxy TLS), request construction, and reading a
 * whole response over an opened connection. */

/* ---------------------------------------------------------------- */
/* One hop over a possibly tunneled connection                      */

/* Conn layer send/recv: pending origin bytes first, then
   the proxy TLS session when one is set, else the socket.
   The proxy session's own BIO does not come through here;
   it reads the socket directly (http_tls.c). */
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
int freya_http_conn_read_headers(Conn *conn, char **block_out,
                             size_t *length_out) {
    char *buffer = NULL;
    size_t length = 0;
    size_t capacity = 0;
    /* Resume offset for the CRLFCRLF search: rescanning the
       whole block after every recv made a drip-fed header
       block quadratic in its length. Only the last three
       bytes can start a terminator the previous scan had
       not seen whole. */
    size_t scan_from = 0;
    for (;;) {
        size_t i;
        int got;
        for (i = scan_from; length >= 4 && i + 3 < length; i++) {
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
        scan_from = length > 3 ? length - 3 : 0;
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


/* Opens the connection for one hop: direct; through an
   HTTP or HTTPS proxy (absolute-form for an http target,
   CONNECT tunnel for https); or through a SOCKS5 tunnel for
   either. auth_value is the Proxy-Authorization value for
   this attempt (Basic first, Digest after a challenge) and
   ca_pem trusts both TLS layers. Returns 1 on success, 0
   with a malloc'd message in *error_out, and -1 when the
   proxy answered CONNECT with 407, with the challenge in
   *challenge_out (possibly NULL) for a Digest retry. */
int freya_http_open_connection(const FreyaHttpRequest *request,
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
            freya_http_buf_append_integer(&connect_request,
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
            freya_http_buf_append_integer(&connect_request,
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
            freya_http_read_framed_response(conn, "CONNECT", &probe, &closed);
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
                freya_http_buf_append_integer(&message, status);
                *error_out = message.failed
                                 ? freya_http_dup_error(
                                       "out of memory")
                                 : message.data;
                return 0;
            }
            if (proxy->allow_ntlm && proxy->username != NULL &&
                freya_http_challenge_is_scheme(challenge, "NTLM")) {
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
char *freya_http_build_request(const FreyaHttpRequest *request,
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
        freya_http_buf_append_integer(&buf, url->port);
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
        freya_http_buf_append_integer(&buf, (long long)body_length);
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
void freya_http_fetch_over(Conn *conn, FreyaHttpTls *origin_tls,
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

