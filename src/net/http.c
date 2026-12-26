#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* HTTP/HTTPS client core: https::get_any_scheme, https::get,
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
 * and proxy policy live in http_internal.h and the
 * http_*.c files beside this one; TLS lives in
 * http_tls.c. This file owns one hop with proxy
 * authentication negotiation, redirect policy, request
 * validation, and request execution. */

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
        int opened = freya_http_open_connection(request, timing, url, &proxy,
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
                    freya_http_fetch_framed(&conn, request, url, method,
                                 headers, body, body_length,
                                 &proxy, auth_value, 1, hop,
                                 &closed);
                    if (hop->result.error == NULL &&
                        hop->status == 407 &&
                        freya_http_challenge_is_scheme(
                            hop->proxy_authenticate, "NTLM")) {
                        freya_http_plain_proxy_ntlm(
                            &conn, request, url, method, headers,
                            body, body_length, &proxy, closed, hop);
                    }
                } else {
                    request_text = freya_http_build_request(
                        request, method, url, headers, body,
                        body_length, &proxy, auth_value, 0,
                        &request_length);
                    if (request_text == NULL) {
                        hop->result.error =
                            freya_http_dup_error("out of memory");
                    } else {
                        freya_http_fetch_over(&conn, origin_tls, method,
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
        if (freya_http_challenge_is_scheme(challenge, "Basic") &&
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
                    freya_http_buf_append_integer(&buf, url->port);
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

void freya_http_request_execute(const FreyaHttpRequest *request,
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
            freya_http_buf_append_integer(&message, request->max_redirects);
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

void freya_http_legacy_get(const char *url, size_t url_length,
                           const char *ca_pem, size_t ca_length,
                           int has_ca, int require_https,
                           int async_form,
                           FreyaHttpResult *result) {
    FreyaHttpRequest request;
    char *url_copy;
    char *ca_copy = NULL;
    memset(result, 0, sizeof *result);
    if (!async_form &&
        (memchr(url, '\0', url_length) != NULL ||
         (has_ca && memchr(ca_pem, '\0', ca_length) != NULL))) {
        result->error =
            freya_http_dup_error("URL is not valid text");
        return;
    }
    if (require_https) {
        int is_https = async_form
            ? url_length >= 8 &&
                  memcmp(url, "https://", 8) == 0
            : freya_http_range_equal_ci(
                  url, url_length < 8 ? url_length : 8,
                  "https://");
        if (!is_https) {
            result->error = freya_http_dup_error(
                "https_get requires an https:// URL; use "
                "https::get_any_scheme for plain HTTP");
            return;
        }
    }
    /* The async form copies the URL with its length and lets
       the engine see the C string, exactly as the VM worker
       has always done; the synchronous form diagnosed any
       embedded NUL above. */
    url_copy = freya_http_copy_range(url, url_length);
    if (has_ca && !(async_form && ca_length == 0)) {
        ca_copy = freya_http_copy_range(ca_pem, ca_length);
    }
    if (url_copy == NULL || (has_ca && ca_copy == NULL &&
                             !(async_form && ca_length == 0))) {
        free(url_copy);
        free(ca_copy);
        result->error = freya_http_dup_error("out of memory");
        return;
    }
    memset(&request, 0, sizeof request);
    request.method = (char *)"GET";
    request.url = url_copy;
    request.body = (char *)"";
    request.max_redirects = 0;
    request.ca_pem = ca_copy;
    request.http_version = FREYA_HTTP_VERSION_AUTO;
    request.accept_encoding = (char *)"gzip, deflate, br";
    /* A CA bundle with a plain http URL is an error on this
       legacy surface, exactly as before; http_request is the
       surface where a bundle may apply to a later https
       hop. The async form is https-only already, so the
       check cannot fire there. */
    if (ca_copy != NULL && ca_copy[0] != '\0') {
        FreyaUrl parsed;
        const char *error = NULL;
        if (!freya_http_parse_url(url_copy, &parsed, &error)) {
            result->error = freya_http_dup_error(error);
            free(url_copy);
            free(ca_copy);
            return;
        }
        if (!parsed.is_https) {
            freya_http_url_free(&parsed);
            result->error = freya_http_dup_error(
                "a CA bundle only applies to https:// URLs");
            free(url_copy);
            free(ca_copy);
            return;
        }
        freya_http_url_free(&parsed);
    }
    freya_http_request_execute(&request, result);
    free(url_copy);
    free(ca_copy);
}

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

