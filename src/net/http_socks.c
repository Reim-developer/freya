#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Proxy selection and proxy authentication. A proxy is used
 * only when the caller passes proxy_url or opts into the
 * environment with use_env_proxy; credentials come only from
 * the explicit username and password fields, never from a
 * URL. The proxy scheme names the wire protocol explicitly:
 * http://, https:// (TLS to the proxy), socks5:// (local
 * DNS), or socks5h:// (remote DNS). */


/* SOCKS5 handshake (RFC 1928, RFC 1929). Proxy selection
 * lives in http_proxy.c. */

/* ---------------------------------------------------------------- */
/* SOCKS5 (RFC 1928, RFC 1929)                                      */

static int conn_recv_exact(Conn *conn, unsigned char *data,
                           size_t length) {
    size_t got = 0;
    while (got < length) {
        int chunk = freya_http_conn_recv(
            conn, (char *)data + got, length - got);
        if (chunk <= 0) {
            return 0;
        }
        got += (size_t)chunk;
    }
    return 1;
}

int freya_http_socks5_connect(Conn *conn, const FreyaUrl *target,
                              const ProxyChoice *choice,
                              char **error_out) {
    unsigned char greeting[3];
    unsigned char reply[4];
    unsigned char request[4 + 1 + 255 + 2];
    size_t request_length;
    int want_auth = choice->username != NULL;
    /* Offer exactly one method: username/password when
       credentials were given, no-auth otherwise. Offering
       both would let the proxy silently downgrade an
       authenticated request to an unauthenticated one. */
    greeting[0] = 5;
    greeting[1] = 1;
    greeting[2] = want_auth ? 2 : 0;
    if (!freya_http_conn_send_all(conn, (const char *)greeting, 3) ||
        !conn_recv_exact(conn, reply, 2)) {
        *error_out = freya_http_dup_error("SOCKS5 proxy handshake "
                                          "failed");
        return 0;
    }
    if (reply[0] != 5) {
        *error_out = freya_http_dup_error("proxy is not SOCKS5");
        return 0;
    }
    if (reply[1] != greeting[2]) {
        *error_out = freya_http_dup_error(
            reply[1] == 0xFF
                ? (want_auth ? "SOCKS5 proxy rejected "
                               "username/password authentication"
                             : "SOCKS5 proxy requires "
                               "authentication; pass proxy_username "
                               "and proxy_password")
                : "SOCKS5 proxy selected an authentication "
                  "method that was not offered");
        return 0;
    }
    if (want_auth) {
        unsigned char auth[1 + 1 + 255 + 1 + 255];
        size_t user_length = strlen(choice->username);
        size_t pass_length = choice->password == NULL
                                 ? 0
                                 : strlen(choice->password);
        size_t at = 0;
        auth[at++] = 1;
        auth[at++] = (unsigned char)user_length;
        memcpy(auth + at, choice->username, user_length);
        at += user_length;
        auth[at++] = (unsigned char)pass_length;
        if (pass_length > 0) {
            memcpy(auth + at, choice->password, pass_length);
            at += pass_length;
        }
        if (!freya_http_conn_send_all(conn, (const char *)auth, at) ||
            !conn_recv_exact(conn, reply, 2)) {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy authentication failed");
            return 0;
        }
        if (reply[0] != 1 || reply[1] != 0) {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy authentication failed");
            return 0;
        }
    }
    request[0] = 5;
    request[1] = 1; /* CONNECT */
    request[2] = 0;
    {
        unsigned char octets[4];
        unsigned char bytes[16];
        if (freya_http_parse_ipv4(target->host, strlen(target->host), octets)) {
            request[3] = 1;
            memcpy(request + 4, octets, 4);
            request_length = 8;
        } else if (freya_http_parse_ipv6(target->host, strlen(target->host),
                              bytes)) {
            request[3] = 4;
            memcpy(request + 4, bytes, 16);
            request_length = 20;
        } else if (choice->kind == FREYA_PROXY_SOCKS5H) {
            size_t host_length = strlen(target->host);
            if (host_length > 255) {
                *error_out = freya_http_dup_error(
                    "host name is too long for SOCKS5 remote DNS");
                return 0;
            }
            request[3] = 3;
            request[4] = (unsigned char)host_length;
            memcpy(request + 5, target->host, host_length);
            request_length = 5 + host_length;
        } else {
            /* socks5:// is the explicit local-DNS choice: the
               name is resolved here and only the address
               crosses to the proxy. */
            unsigned char addr[16];
            int is_ipv6 = 0;
            const char *resolve_error = NULL;
            int resolve_timed_out = 0;
            if (!freya_net_resolve_timeout(
                    target->host, addr, &is_ipv6,
                    conn->timing.connect_timeout_ms,
                    conn->timing.deadline_ms, &resolve_error,
                    &resolve_timed_out)) {
                StrBuf message;
                memset(&message, 0, sizeof message);
                freya_http_buf_append_text(
                    &message, "SOCKS5 local DNS resolution failed: ");
                freya_http_buf_append_text(&message, resolve_error);
                *error_out = message.failed
                                 ? freya_http_dup_error(
                                       "out of memory")
                                 : message.data;
                return 0;
            }
            if (is_ipv6) {
                request[3] = 4;
                memcpy(request + 4, addr, 16);
                request_length = 20;
            } else {
                request[3] = 1;
                memcpy(request + 4, addr, 4);
                request_length = 8;
            }
        }
    }
    request[request_length++] =
        (unsigned char)((target->port >> 8) & 0xFF);
    request[request_length++] =
        (unsigned char)(target->port & 0xFF);
    if (!freya_http_conn_send_all(conn, (const char *)request,
                                  request_length) ||
        !conn_recv_exact(conn, reply, 4)) {
        *error_out = freya_http_dup_error("SOCKS5 proxy CONNECT "
                                          "failed");
        return 0;
    }
    if (reply[0] != 5) {
        *error_out = freya_http_dup_error("proxy is not SOCKS5");
        return 0;
    }
    if (reply[1] != 0) {
        static const char *const reasons[] = {
            "general SOCKS server failure",
            "connection not allowed by ruleset",
            "network unreachable",
            "host unreachable",
            "connection refused",
            "TTL expired",
            "command not supported",
            "address type not supported",
        };
        StrBuf message;
        memset(&message, 0, sizeof message);
        freya_http_buf_append_text(&message,
                                   "SOCKS5 proxy CONNECT failed: ");
        if (reply[1] >= 1 && reply[1] <= 8) {
            freya_http_buf_append_text(&message,
                                       reasons[reply[1] - 1]);
        } else {
            freya_http_buf_append_text(&message, "reply code ");
            freya_http_buf_append_integer(&message, reply[1]);
        }
        *error_out = message.failed
                         ? freya_http_dup_error("out of memory")
                         : message.data;
        return 0;
    }
    /* Bound address and port: read and discard exactly, so
       the tunnel stream starts at the next byte. */
    {
        unsigned char bound[1 + 255 + 2];
        size_t bound_length;
        if (reply[3] == 1) {
            bound_length = 4 + 2;
        } else if (reply[3] == 4) {
            bound_length = 16 + 2;
        } else if (reply[3] == 3) {
            if (!conn_recv_exact(conn, bound, 1)) {
                *error_out = freya_http_dup_error(
                    "SOCKS5 proxy CONNECT failed");
                return 0;
            }
            bound_length = bound[0] + 2;
            if (!conn_recv_exact(conn, bound, bound_length)) {
                *error_out = freya_http_dup_error(
                    "SOCKS5 proxy CONNECT failed");
                return 0;
            }
            return 1;
        } else {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy reply has an unknown address type");
            return 0;
        }
        if (!conn_recv_exact(conn, bound, bound_length)) {
            *error_out = freya_http_dup_error(
                "SOCKS5 proxy CONNECT failed");
            return 0;
        }
    }
    return 1;
}
