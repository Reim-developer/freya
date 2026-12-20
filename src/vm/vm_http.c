#define _POSIX_C_SOURCE 200809L

#include "vm/net.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#endif

#if defined(_MSC_VER)
/* mbedTLS PSA headers use a zero-sized array member, which
   MSVC reports as C4200 under /W4; the warning is in the
   third-party header, not in this file. */
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

/* HTTP/HTTPS client: std.http_get, std.https_get,
 * std.https_get_ca, and std.http_request.
 *
 * Policy is explicit, never ambient:
 *   - The legacy GET functions do not follow redirects and
 *     always connect directly. Their semantics do not change.
 *   - std.http_request follows redirects only up to the
 *     caller's max_redirects (0 means do not follow), rejects
 *     an https-to-http downgrade unless the caller opts in,
 *     strips Authorization and Cookie when the origin
 *     changes, and detects redirect loops before fetching a
 *     repeated method-plus-URL pair.
 *   - A proxy is used only when the caller passes proxy_url
 *     or opts into the environment with use_env_proxy. Proxy
 *     credentials come only from the explicit username and
 *     password fields; userinfo in any URL is rejected, so a
 *     credential is never picked up silently from a string.
 *   - Certificate verification is always required (see
 *     net.h); through a CONNECT tunnel the certificate is
 *     still verified against the origin host, never the
 *     proxy.
 *
 * The client speaks HTTP/1.1 with "Connection: close",
 * decodes chunked transfer encoding, honors Content-Length,
 * caps the response at 64 MiB, and times out after 30 seconds
 * of socket inactivity. The status code is not part of the
 * result: a final 404 body is Ok like any other body, and
 * only transport, policy, and protocol failures are Err. */

#define FREYA_HTTP_RESPONSE_LIMIT (64u * 1024u * 1024u)
#define FREYA_HTTP_REQUEST_LIMIT (64u * 1024u * 1024u)
#define FREYA_HTTP_HEADER_LIMIT 65536u
#define FREYA_HTTP_MAX_HEADERS 128u
#define FREYA_HTTP_MAX_REDIRECTS 100

/* ---------------------------------------------------------------- */
/* Small owned-string helpers                                       */

static char *copy_range(const char *start, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}

static char *dup_text(const char *text) {
    return copy_range(text, strlen(text));
}

static char *dup_error(const char *message) {
    return dup_text(message);
}

/* Growable byte buffer for request construction. Invariant:
   data is NULL or NUL-terminated at length, and failed is
   sticky so callers check once at the end. */
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
    int failed;
} StrBuf;

static void buf_append(StrBuf *buf, const char *data, size_t length) {
    size_t needed;
    if (buf->failed) {
        return;
    }
    needed = buf->length + length + 1;
    if (needed > buf->capacity) {
        size_t next = buf->capacity == 0 ? 256 : buf->capacity;
        char *grown;
        while (next < needed) {
            next *= 2;
        }
        grown = (char *)realloc(buf->data, next);
        if (grown == NULL) {
            buf->failed = 1;
            return;
        }
        buf->data = grown;
        buf->capacity = next;
    }
    memcpy(buf->data + buf->length, data, length);
    buf->length += length;
    buf->data[buf->length] = '\0';
}

static void buf_append_text(StrBuf *buf, const char *text) {
    buf_append(buf, text, strlen(text));
}

static void buf_append_int(StrBuf *buf, long long value) {
    char digits[32];
    snprintf(digits, sizeof digits, "%lld", value);
    buf_append_text(buf, digits);
}

static int text_equal_ci(const char *left, const char *right) {
    while (*left != '\0' && *right != '\0') {
        if (tolower((unsigned char)*left) !=
            tolower((unsigned char)*right)) {
            return 0;
        }
        left++;
        right++;
    }
    return *left == *right;
}

static int range_equal_ci(const char *left, size_t length,
                          const char *right) {
    size_t i;
    if (strlen(right) != length) {
        return 0;
    }
    for (i = 0; i < length; i++) {
        if (tolower((unsigned char)left[i]) !=
            tolower((unsigned char)right[i])) {
            return 0;
        }
    }
    return 1;
}

/* RFC 9110 token: the only shape a method or header name may
   take, so neither can inject a request line or header. */
static int is_token(const char *text, size_t length) {
    static const char specials[] = "!#$%&'*+-.^_`|~";
    size_t i;
    if (length == 0) {
        return 0;
    }
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        if (!isalnum(c) && strchr(specials, c) == NULL) {
            return 0;
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* URL parsing and resolution                                       */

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

static void url_free(FreyaUrl *url) {
    free(url->host);
    free(url->path);
    memset(url, 0, sizeof *url);
}

static int url_bytes_ok(const char *text, size_t length) {
    size_t i;
    for (i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c <= ' ' || c == 0x7f) {
            return 0;
        }
    }
    return 1;
}

/* Parses url into out. The scheme matches case-insensitively,
   per RFC 3986. Returns 1 on success; on failure returns 0
   with a static message in *error_out and out left clean. */
static int parse_url(const char *url, FreyaUrl *out,
                     const char **error_out) {
    const char *cursor;
    const char *authority_end;
    const char *path_start;
    memset(out, 0, sizeof *out);
    if (range_equal_ci(url, strlen(url) < 8 ? strlen(url) : 8,
                       "https://") &&
        strlen(url) >= 8) {
        out->is_https = 1;
        out->port = 443;
        cursor = url + 8;
    } else if (strlen(url) >= 7 &&
               range_equal_ci(url, 7, "http://")) {
        out->port = 80;
        cursor = url + 7;
    } else {
        *error_out = "URL must start with http:// or https://";
        return 0;
    }
    authority_end = cursor;
    while (*authority_end != '\0' && *authority_end != '/' &&
           *authority_end != '?' && *authority_end != '#') {
        authority_end++;
    }
    if (authority_end == cursor) {
        *error_out = "URL has no host";
        return 0;
    }
    if (memchr(cursor, '@', (size_t)(authority_end - cursor)) !=
        NULL) {
        *error_out = "URL userinfo is not supported";
        return 0;
    }
    if (!url_bytes_ok(cursor, (size_t)(authority_end - cursor))) {
        *error_out = "URL contains whitespace or control bytes";
        return 0;
    }
    if (cursor[0] == '[') {
        const char *close_bracket =
            (const char *)memchr(cursor, ']',
                                 (size_t)(authority_end - cursor));
        if (close_bracket == NULL || close_bracket == cursor + 1) {
            *error_out = "URL has a malformed IPv6 host";
            return 0;
        }
        out->host_is_ipv6 = 1;
        out->host = copy_range(cursor + 1,
                               (size_t)(close_bracket - cursor - 1));
        cursor = close_bracket + 1;
        if (cursor < authority_end && *cursor != ':') {
            *error_out = "URL has a malformed authority";
            goto fail;
        }
    } else {
        const char *colon =
            (const char *)memchr(cursor, ':',
                                 (size_t)(authority_end - cursor));
        const char *host_end = colon == NULL ? authority_end : colon;
        if (host_end == cursor) {
            *error_out = "URL has no host";
            return 0;
        }
        out->host = copy_range(cursor, (size_t)(host_end - cursor));
        cursor = host_end;
    }
    if (out->host == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    if (cursor < authority_end && *cursor == ':') {
        long port = 0;
        const char *digits = cursor + 1;
        if (digits == authority_end) {
            *error_out = "URL port is empty";
            goto fail;
        }
        for (; digits < authority_end; digits++) {
            if (!isdigit((unsigned char)*digits)) {
                *error_out = "URL port is not a number";
                goto fail;
            }
            port = port * 10 + (*digits - '0');
            if (port > 65535) {
                *error_out = "URL port is out of range";
                goto fail;
            }
        }
        if (port == 0) {
            *error_out = "URL port is out of range";
            goto fail;
        }
        out->port = (int)port;
        out->port_explicit = 1;
    }
    path_start = authority_end;
    if (*path_start == '\0' || *path_start == '#') {
        out->path = copy_range("/", 1);
    } else if (*path_start == '?') {
        size_t query_length = strcspn(path_start, "#");
        out->path = (char *)malloc(query_length + 2);
        if (out->path != NULL) {
            out->path[0] = '/';
            memcpy(out->path + 1, path_start, query_length);
            out->path[query_length + 1] = '\0';
        }
    } else {
        out->path = copy_range(path_start, strcspn(path_start, "#"));
    }
    if (out->path == NULL) {
        *error_out = "out of memory";
        goto fail;
    }
    if (!url_bytes_ok(out->path, strlen(out->path))) {
        *error_out = "URL contains whitespace or control bytes";
        goto fail;
    }
    return 1;
fail:
    url_free(out);
    return 0;
}

/* Renders scheme://authority for url, with the port only
   when it was explicit or always_port is set. */
static void buf_append_authority(StrBuf *buf, const FreyaUrl *url,
                                 int always_port) {
    buf_append_text(buf, url->is_https ? "https://" : "http://");
    if (url->host_is_ipv6) {
        buf_append_text(buf, "[");
    }
    buf_append_text(buf, url->host);
    if (url->host_is_ipv6) {
        buf_append_text(buf, "]");
    }
    if (always_port || url->port_explicit) {
        buf_append_text(buf, ":");
        buf_append_int(buf, url->port);
    }
}

static char *url_render(const FreyaUrl *url) {
    StrBuf buf;
    memset(&buf, 0, sizeof buf);
    buf_append_authority(&buf, url, 0);
    buf_append_text(&buf, url->path);
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

/* Origin identity for credential stripping: scheme, host
   (case-insensitive), and effective port. Any change strips
   Authorization and Cookie, including a scheme upgrade on
   the same host; the caller re-adds credentials explicitly
   when a hop is trusted. */
static int same_origin(const FreyaUrl *left, const FreyaUrl *right) {
    return left->is_https == right->is_https &&
           left->port == right->port &&
           text_equal_ci(left->host, right->host);
}

/* Loop identity: method plus normalized URL (lowercase host,
   effective port always present). The method is part of the
   key because a 303 from POST /submit to GET /submit is a
   legitimate hop, while GET to the same GET is a loop. */
static char *loop_key(const char *method, const FreyaUrl *url) {
    StrBuf buf;
    size_t i;
    memset(&buf, 0, sizeof buf);
    buf_append_text(&buf, method);
    buf_append_text(&buf, " ");
    buf_append_text(&buf, url->is_https ? "https://" : "http://");
    for (i = 0; url->host[i] != '\0'; i++) {
        char lowered = (char)tolower((unsigned char)url->host[i]);
        buf_append(&buf, &lowered, 1);
    }
    buf_append_text(&buf, ":");
    buf_append_int(&buf, url->port);
    buf_append_text(&buf, url->path);
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    return buf.data;
}

/* RFC 3986 section 5.2.4 dot-segment removal, in place on a
   path that starts with '/'. Query text is never passed
   here. */
static void remove_dot_segments(char *path) {
    char *read_at = path;
    char *write_at = path;
    while (*read_at != '\0') {
        if (strncmp(read_at, "/./", 3) == 0) {
            read_at += 2;
        } else if (strcmp(read_at, "/.") == 0) {
            read_at[1] = '\0';
        } else if (strncmp(read_at, "/../", 4) == 0) {
            read_at += 3;
            while (write_at > path && write_at[-1] != '/') {
                write_at--;
            }
            if (write_at > path) {
                write_at--;
            }
        } else if (strcmp(read_at, "/..") == 0) {
            read_at[1] = '\0';
            while (write_at > path && write_at[-1] != '/') {
                write_at--;
            }
            if (write_at > path) {
                write_at--;
            }
        } else {
            /* Move one whole segment, including its slash. */
            *write_at++ = *read_at++;
            while (*read_at != '\0' && *read_at != '/') {
                *write_at++ = *read_at++;
            }
        }
    }
    *write_at = '\0';
    if (path[0] == '\0') {
        path[0] = '/';
        path[1] = '\0';
    }
}

/* Resolves a Location value against the current URL, RFC
   3986 section 5.2. Returns a malloc'd absolute URL, or NULL
   with a static message in *error_out. A redirect to a
   scheme other than http/https is an error, never a silent
   protocol switch. */
static char *resolve_location(const FreyaUrl *base,
                              const char *location,
                              const char **error_out) {
    StrBuf buf;
    const char *fragment;
    size_t length;
    memset(&buf, 0, sizeof buf);
    if (!url_bytes_ok(location, strlen(location))) {
        *error_out = "redirect Location contains whitespace or "
                     "control bytes";
        return NULL;
    }
    fragment = strchr(location, '#');
    length = fragment == NULL ? strlen(location)
                              : (size_t)(fragment - location);
    if (length == 0) {
        return url_render(base);
    }
    /* Absolute URI with a scheme: only http/https may follow. */
    {
        size_t i;
        if (isalpha((unsigned char)location[0])) {
            for (i = 1; i < length; i++) {
                char c = location[i];
                if (c == ':') {
                    if ((i == 4 && range_equal_ci(location, 4,
                                                  "http")) ||
                        (i == 5 && range_equal_ci(location, 5,
                                                  "https"))) {
                        return copy_range(location, length);
                    }
                    *error_out =
                        "redirect to a non-http(s) URL is rejected";
                    return NULL;
                }
                if (!isalnum((unsigned char)c) && c != '+' &&
                    c != '-' && c != '.') {
                    break;
                }
            }
        }
    }
    if (length >= 2 && location[0] == '/' && location[1] == '/') {
        /* Scheme-relative: inherit the scheme, take the new
           authority and path as written. */
        buf_append_text(&buf, base->is_https ? "https:" : "http:");
        buf_append(&buf, location, length);
    } else if (location[0] == '/') {
        char *path = copy_range(location, length);
        char *query;
        if (path == NULL) {
            *error_out = "out of memory";
            return NULL;
        }
        query = strchr(path, '?');
        if (query != NULL) {
            *query = '\0';
        }
        remove_dot_segments(path);
        buf_append_authority(&buf, base, 0);
        buf_append_text(&buf, path);
        if (query != NULL) {
            buf_append_text(&buf, "?");
            buf_append_text(&buf, query + 1);
        }
        free(path);
    } else if (location[0] == '?') {
        const char *base_query = strchr(base->path, '?');
        buf_append_authority(&buf, base, 0);
        buf_append(&buf, base->path,
                   base_query == NULL
                       ? strlen(base->path)
                       : (size_t)(base_query - base->path));
        buf_append(&buf, location, length);
    } else {
        /* Relative path: merge with the base path's directory,
           then remove dot segments from the merged path. */
        char *merged;
        char *query;
        const char *base_query = strchr(base->path, '?');
        size_t base_path_length =
            base_query == NULL ? strlen(base->path)
                               : (size_t)(base_query - base->path);
        size_t directory = base_path_length;
        while (directory > 0 && base->path[directory - 1] != '/') {
            directory--;
        }
        merged = (char *)malloc(directory + length + 1);
        if (merged == NULL) {
            *error_out = "out of memory";
            return NULL;
        }
        memcpy(merged, base->path, directory);
        memcpy(merged + directory, location, length);
        merged[directory + length] = '\0';
        query = strchr(merged, '?');
        if (query != NULL) {
            *query = '\0';
        }
        remove_dot_segments(merged);
        buf_append_authority(&buf, base, 0);
        buf_append_text(&buf, merged);
        if (query != NULL) {
            buf_append_text(&buf, "?");
            buf_append_text(&buf, query + 1);
        }
        free(merged);
    }
    if (buf.failed) {
        free(buf.data);
        *error_out = "out of memory";
        return NULL;
    }
    return buf.data;
}

/* ---------------------------------------------------------------- */
/* Request headers                                                  */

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

static void headers_free(HeaderList *list) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        free(list->items[i].name);
        free(list->items[i].value);
    }
    free(list->items);
    memset(list, 0, sizeof *list);
}

static int headers_push(HeaderList *list, char *name, char *value) {
    if (list->count == list->capacity) {
        size_t next = list->capacity == 0 ? 8 : list->capacity * 2;
        HttpHeader *grown = (HttpHeader *)realloc(
            list->items, next * sizeof *grown);
        if (grown == NULL) {
            return 0;
        }
        list->items = grown;
        list->capacity = next;
    }
    list->items[list->count].name = name;
    list->items[list->count].value = value;
    list->count++;
    return 1;
}

static int header_is_reserved(const char *name) {
    static const char *const reserved[] = {
        "host", "content-length", "connection",
        "transfer-encoding", "proxy-authorization",
        "proxy-connection",
    };
    size_t i;
    for (i = 0; i < sizeof reserved / sizeof reserved[0]; i++) {
        if (text_equal_ci(name, reserved[i])) {
            return 1;
        }
    }
    return 0;
}

static int header_is_sensitive(const char *name) {
    return text_equal_ci(name, "authorization") ||
           text_equal_ci(name, "cookie") ||
           text_equal_ci(name, "cookie2");
}

/* Parses one "Name: value" line into the list. */
static int headers_add_line(HeaderList *list, const char *line,
                            const char **error_out) {
    const char *colon = strchr(line, ':');
    const char *value;
    const char *value_end;
    char *name;
    char *value_copy;
    size_t i;
    if (colon == NULL || !is_token(line, (size_t)(colon - line))) {
        *error_out = "header must be a \"Name: value\" line with a "
                     "token name";
        return 0;
    }
    name = copy_range(line, (size_t)(colon - line));
    if (name == NULL) {
        *error_out = "out of memory";
        return 0;
    }
    if (header_is_reserved(name)) {
        free(name);
        *error_out = "header is owned by the client and must not "
                     "be set by the caller";
        return 0;
    }
    value = colon + 1;
    while (*value == ' ' || *value == '\t') {
        value++;
    }
    value_end = value + strlen(value);
    while (value_end > value &&
           (value_end[-1] == ' ' || value_end[-1] == '\t')) {
        value_end--;
    }
    for (i = 0; value + i < value_end; i++) {
        unsigned char c = (unsigned char)value[i];
        if ((c < ' ' && c != '\t') || c == 0x7f) {
            free(name);
            *error_out = "header value contains control bytes";
            return 0;
        }
    }
    value_copy = copy_range(value, (size_t)(value_end - value));
    if (value_copy == NULL || !headers_push(list, name, value_copy)) {
        free(name);
        free(value_copy);
        *error_out = "out of memory";
        return 0;
    }
    return 1;
}

/* Removes every header whose name matches predicate. */
static void headers_remove_if(HeaderList *list,
                              int (*predicate)(const char *)) {
    size_t read_at;
    size_t write_at = 0;
    for (read_at = 0; read_at < list->count; read_at++) {
        if (predicate(list->items[read_at].name)) {
            free(list->items[read_at].name);
            free(list->items[read_at].value);
        } else {
            list->items[write_at++] = list->items[read_at];
        }
    }
    list->count = write_at;
}

static int header_is_content(const char *name) {
    return range_equal_ci(name, strlen(name) < 8 ? strlen(name) : 8,
                          "content-") &&
           strlen(name) >= 8;
}

static int headers_has(const HeaderList *list, const char *name) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (text_equal_ci(list->items[i].name, name)) {
            return 1;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* Proxy selection                                                  */

/* The proxy chosen for one hop. Invariant: when use is set,
   proxy is a parsed http URL for the proxy itself (the proxy
   connection is always plain HTTP; https targets tunnel
   through it with CONNECT), and auth_value is NULL or the
   complete "Basic ..." value built from the explicit
   credential fields. */
typedef struct {
    int use;
    FreyaUrl proxy;
    char *auth_value;
} ProxyChoice;

static void proxy_choice_free(ProxyChoice *choice) {
    url_free(&choice->proxy);
    free(choice->auth_value);
    memset(choice, 0, sizeof *choice);
}

/* Base64 for the Basic credential. This is an encoding, not
   cryptography; the C standard library has no base64 and the
   mbedTLS base64 module is not part of the linked config, so
   the encoder lives here with its alphabet in one place. */
static char *base64_encode(const char *data, size_t length) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
        "0123456789+/";
    size_t out_length = ((length + 2) / 3) * 4;
    char *out = (char *)malloc(out_length + 1);
    size_t i;
    size_t at = 0;
    if (out == NULL) {
        return NULL;
    }
    for (i = 0; i < length; i += 3) {
        size_t remaining = length - i;
        unsigned triple = (unsigned)(unsigned char)data[i] << 16;
        if (remaining > 1) {
            triple |= (unsigned)(unsigned char)data[i + 1] << 8;
        }
        if (remaining > 2) {
            triple |= (unsigned)(unsigned char)data[i + 2];
        }
        out[at++] = alphabet[(triple >> 18) & 63];
        out[at++] = alphabet[(triple >> 12) & 63];
        out[at++] = remaining > 1 ? alphabet[(triple >> 6) & 63]
                                  : '=';
        out[at++] = remaining > 2 ? alphabet[triple & 63] : '=';
    }
    out[at] = '\0';
    return out;
}

static char *proxy_auth_value(const FreyaHttpRequest *request,
                              const char **error_out) {
    StrBuf plain;
    char *encoded;
    char *value;
    size_t i;
    if (request->proxy_username == NULL ||
        request->proxy_username[0] == '\0') {
        if (request->proxy_password != NULL &&
            request->proxy_password[0] != '\0') {
            *error_out = "proxy_password requires proxy_username";
            return NULL;
        }
        return NULL;
    }
    for (i = 0; request->proxy_username[i] != '\0'; i++) {
        unsigned char c = (unsigned char)request->proxy_username[i];
        if (c == ':' || c < ' ' || c == 0x7f) {
            *error_out = "proxy_username must not contain ':' or "
                         "control bytes";
            return NULL;
        }
    }
    if (request->proxy_password != NULL) {
        for (i = 0; request->proxy_password[i] != '\0'; i++) {
            unsigned char c =
                (unsigned char)request->proxy_password[i];
            if (c < ' ' || c == 0x7f) {
                *error_out = "proxy_password must not contain "
                             "control bytes";
                return NULL;
            }
        }
    }
    memset(&plain, 0, sizeof plain);
    buf_append_text(&plain, request->proxy_username);
    buf_append_text(&plain, ":");
    buf_append_text(&plain, request->proxy_password == NULL
                                ? ""
                                : request->proxy_password);
    if (plain.failed) {
        free(plain.data);
        *error_out = "out of memory";
        return NULL;
    }
    encoded = base64_encode(plain.data, plain.length);
    free(plain.data);
    if (encoded == NULL) {
        *error_out = "out of memory";
        return NULL;
    }
    value = (char *)malloc(strlen(encoded) + 7);
    if (value == NULL) {
        free(encoded);
        *error_out = "out of memory";
        return NULL;
    }
    snprintf(value, strlen(encoded) + 7, "Basic %s", encoded);
    free(encoded);
    return value;
}

/* Parses a proxy address: an http:// URL, or bare host:port
   when allow_bare is set (the environment convention). The
   proxy scheme must be http: the connection to the proxy is
   plain, and an https target is protected by the CONNECT
   tunnel plus TLS to the origin, so an https proxy URL would
   promise a second TLS layer this client does not speak.
   Userinfo is rejected: credentials are explicit fields. A
   missing port means 8080, the conventional HTTP proxy port.
   A path other than "/" is rejected rather than ignored. */
static int parse_proxy(const char *text, int allow_bare,
                       FreyaUrl *out, const char **error_out) {
    char *with_scheme = NULL;
    const char *url_text = text;
    if (strstr(text, "://") == NULL) {
        if (!allow_bare) {
            *error_out = "proxy_url must start with http://";
            return 0;
        }
        with_scheme = (char *)malloc(strlen(text) + 8);
        if (with_scheme == NULL) {
            *error_out = "out of memory";
            return 0;
        }
        snprintf(with_scheme, strlen(text) + 8, "http://%s", text);
        url_text = with_scheme;
    }
    if (!parse_url(url_text, out, error_out)) {
        free(with_scheme);
        if (strcmp(*error_out, "URL userinfo is not supported") ==
            0) {
            *error_out = "proxy credentials must be passed "
                         "explicitly, not in the proxy URL";
        }
        return 0;
    }
    free(with_scheme);
    if (out->is_https) {
        url_free(out);
        *error_out = "proxy_url must use http://; https targets "
                     "tunnel through CONNECT";
        return 0;
    }
    if (strcmp(out->path, "/") != 0) {
        url_free(out);
        *error_out = "proxy_url must not contain a path or query";
        return 0;
    }
    if (!out->port_explicit) {
        out->port = 8080;
    }
    return 1;
}

/* Parses dotted IPv4 into four octets. Returns 0 when text
   is not exactly that shape. */
static int parse_ipv4(const char *text, size_t length,
                      unsigned octets[4]) {
    size_t at = 0;
    int part;
    for (part = 0; part < 4; part++) {
        unsigned value = 0;
        int digits = 0;
        while (at < length && isdigit((unsigned char)text[at])) {
            value = value * 10 + (unsigned)(text[at] - '0');
            if (value > 255) {
                return 0;
            }
            at++;
            digits++;
        }
        if (digits == 0) {
            return 0;
        }
        octets[part] = value;
        if (part < 3) {
            if (at >= length || text[at] != '.') {
                return 0;
            }
            at++;
        }
    }
    return at == length;
}

/* One NO_PROXY entry against a target host and port. Rules,
   matching the curl and Go conventions: matching is
   case-insensitive; "*" matches everything; a domain entry,
   with or without a leading dot, matches the host itself and
   any subdomain; an IP literal entry matches only itself; an
   IPv4 CIDR entry matches hosts inside the range; and an
   entry with ":port" matches only that port. */
static int no_proxy_entry_matches(const char *entry, size_t length,
                                  const char *host, int port) {
    const char *slash = (const char *)memchr(entry, '/', length);
    if (length == 1 && entry[0] == '*') {
        return 1;
    }
    if (slash != NULL) {
        unsigned network[4];
        unsigned target[4];
        long prefix = 0;
        const char *digits = slash + 1;
        const char *end = entry + length;
        unsigned mask;
        unsigned network_bits;
        unsigned target_bits;
        if (!parse_ipv4(entry, (size_t)(slash - entry), network) ||
            !parse_ipv4(host, strlen(host), target) ||
            digits == end) {
            return 0;
        }
        for (; digits < end; digits++) {
            if (!isdigit((unsigned char)*digits)) {
                return 0;
            }
            prefix = prefix * 10 + (*digits - '0');
            if (prefix > 32) {
                return 0;
            }
        }
        mask = prefix == 0 ? 0u : (0xFFFFFFFFu << (32 - prefix));
        network_bits = (network[0] << 24) | (network[1] << 16) |
                       (network[2] << 8) | network[3];
        target_bits = (target[0] << 24) | (target[1] << 16) |
                      (target[2] << 8) | target[3];
        return (network_bits & mask) == (target_bits & mask);
    }
    {
        size_t host_length = strlen(host);
        size_t entry_length = length;
        unsigned octets[4];
        /* Split an optional :port. A bracketed IPv6 entry
           keeps its brackets here and loses them below; a
           bare entry with several colons is an IPv6 literal
           with no port. */
        if (entry[0] == '[') {
            const char *close_bracket =
                (const char *)memchr(entry, ']', length);
            if (close_bracket == NULL) {
                return 0;
            }
            if (close_bracket + 1 < entry + length) {
                const char *digits = close_bracket + 2;
                long entry_port = 0;
                if (close_bracket[1] != ':' || digits >= entry + length) {
                    return 0;
                }
                for (; digits < entry + length; digits++) {
                    if (!isdigit((unsigned char)*digits)) {
                        return 0;
                    }
                    entry_port = entry_port * 10 + (*digits - '0');
                }
                if (entry_port != port) {
                    return 0;
                }
            }
            entry++;
            entry_length = (size_t)(close_bracket - entry);
            return range_equal_ci(entry, entry_length, host);
        }
        {
            const char *colon =
                (const char *)memchr(entry, ':', length);
            const char *second =
                colon == NULL
                    ? NULL
                    : (const char *)memchr(
                          colon + 1, ':',
                          length - (size_t)(colon + 1 - entry));
            if (colon != NULL && second == NULL) {
                const char *digits = colon + 1;
                long entry_port = 0;
                if (digits >= entry + length) {
                    return 0;
                }
                for (; digits < entry + length; digits++) {
                    if (!isdigit((unsigned char)*digits)) {
                        return 0;
                    }
                    entry_port = entry_port * 10 + (*digits - '0');
                    if (entry_port > 65535) {
                        return 0;
                    }
                }
                if (entry_port != port) {
                    return 0;
                }
                entry_length = (size_t)(colon - entry);
            }
        }
        if (entry_length > 0 && entry[0] == '.') {
            entry++;
            entry_length--;
        }
        if (entry_length == 0) {
            return 0;
        }
        if (range_equal_ci(entry, entry_length, host)) {
            return 1;
        }
        /* Suffix matching is for domain names only: an IP
           entry must not match a longer host that merely ends
           with the same digits. */
        if (parse_ipv4(entry, entry_length, octets) ||
            memchr(entry, ':', entry_length) != NULL) {
            return 0;
        }
        if (host_length <= entry_length ||
            host[host_length - entry_length - 1] != '.') {
            return 0;
        }
        {
            const char *suffix = host + host_length - entry_length;
            size_t i;
            for (i = 0; i < entry_length; i++) {
                if (tolower((unsigned char)suffix[i]) !=
                    tolower((unsigned char)entry[i])) {
                    return 0;
                }
            }
            return 1;
        }
    }
}

static int no_proxy_matches(const char *list, const char *host,
                            int port) {
    const char *cursor = list;
    while (*cursor != '\0') {
        const char *start;
        const char *end;
        while (*cursor == ',' || *cursor == ' ' || *cursor == '\t') {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }
        start = cursor;
        while (*cursor != '\0' && *cursor != ',' &&
               *cursor != ' ' && *cursor != '\t') {
            cursor++;
        }
        end = cursor;
        if (no_proxy_entry_matches(start, (size_t)(end - start),
                                   host, port)) {
            return 1;
        }
    }
    return 0;
}

static const char *env_first_set(const char *upper,
                                 const char *lower) {
    const char *value = getenv(upper);
    if (value != NULL && value[0] != '\0') {
        return value;
    }
    value = getenv(lower);
    if (value != NULL && value[0] != '\0') {
        return value;
    }
    return NULL;
}

/* Chooses the proxy for one hop. An explicit proxy_url wins
   over the environment and is never bypassed by NO_PROXY:
   naming a proxy is the instruction. The environment is read
   only under use_env_proxy, per hop, because a redirect can
   change the scheme and host the variables apply to. */
static int choose_proxy(const FreyaHttpRequest *request,
                        const FreyaUrl *target, ProxyChoice *out,
                        const char **error_out) {
    memset(out, 0, sizeof *out);
    out->auth_value = proxy_auth_value(request, error_out);
    if (*error_out != NULL) {
        return 0;
    }
    if (request->proxy_url != NULL &&
        request->proxy_url[0] != '\0') {
        if (!parse_proxy(request->proxy_url, 0, &out->proxy,
                         error_out)) {
            proxy_choice_free(out);
            return 0;
        }
        out->use = 1;
        return 1;
    }
    if (!request->use_env_proxy) {
        free(out->auth_value);
        out->auth_value = NULL;
        return 1;
    }
    {
        const char *no_proxy = env_first_set("NO_PROXY", "no_proxy");
        const char *value;
        if (no_proxy != NULL &&
            no_proxy_matches(no_proxy, target->host, target->port)) {
            free(out->auth_value);
            out->auth_value = NULL;
            return 1;
        }
        value = target->is_https
                    ? env_first_set("HTTPS_PROXY", "https_proxy")
                    : env_first_set("HTTP_PROXY", "http_proxy");
        if (value == NULL) {
            free(out->auth_value);
            out->auth_value = NULL;
            return 1;
        }
        if (!parse_proxy(value, 1, &out->proxy, error_out)) {
            proxy_choice_free(out);
            return 0;
        }
        out->use = 1;
        return 1;
    }
}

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
typedef struct {
    int status;
    char *location;
    FreyaHttpResult result;
} HopResult;

static void hop_free(HopResult *hop) {
    free(hop->location);
    free(hop->result.body);
    free(hop->result.error);
    memset(hop, 0, sizeof *hop);
}

/* Turns a complete raw response into a hop outcome. Takes
   ownership of response in all cases. Interim 1xx responses
   (100 Continue, 103 Early Hints) are skipped: they carry
   no body and the final response follows in the same
   buffer. HEAD, 204, and 304 responses have no body by
   definition, whatever their headers claim. */
static void parse_response(char *response, size_t length,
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
            hop->result.error = dup_error("response is not HTTP");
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
                    dup_error("response status line is malformed");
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
                dup_error("response headers are incomplete");
            return;
        }
        if (status >= 100 && status < 200 && status != 101) {
            offset = (size_t)(headers_end + 4 - response);
            continue;
        }
        hop->status = status;
        if (find_header(response + offset, headers_end, "location",
                        &value, &value_length) &&
            value_length > 0) {
            hop->location = copy_range(value, value_length);
            if (hop->location == NULL) {
                free(response);
                hop->result.error = dup_error("out of memory");
                return;
            }
        }
        {
            char *body = headers_end + 4;
            size_t body_length = length - (size_t)(body - response);
            if (text_equal_ci(method, "HEAD") || status == 204 ||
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
                    hop->result.error = dup_error(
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
                    hop->result.error = dup_error(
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
static int response_reserve(char **buffer, size_t *capacity,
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

/* A connected socket plus bytes already read past the
   CONNECT response headers. Invariant: pending bytes are
   delivered before any further recv, so TLS records that
   arrived in the same packet as the proxy's 200 response
   are never lost. */
typedef struct {
    FreyaSocket sock;
    char *pending;
    size_t pending_length;
    size_t pending_at;
} Conn;

static int conn_recv(Conn *conn, char *data, size_t length) {
    if (conn->pending_at < conn->pending_length) {
        size_t available = conn->pending_length - conn->pending_at;
        size_t take = available < length ? available : length;
        memcpy(data, conn->pending + conn->pending_at, take);
        conn->pending_at += take;
        return (int)take;
    }
    return freya_net_recv(conn->sock, data, length);
}

static void conn_close(Conn *conn) {
    free(conn->pending);
    conn->pending = NULL;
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
                    conn->pending = copy_range(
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
            !response_reserve(&buffer, &capacity, length, 4096)) {
            free(buffer);
            return 0;
        }
        got = freya_net_recv(conn->sock, buffer + length, 4096);
        if (got <= 0) {
            free(buffer);
            return 0;
        }
        length += (size_t)got;
        buffer[length] = '\0';
    }
}

/* Opens the connection for one hop: direct, through a plain
   HTTP proxy (the request itself carries the absolute URL),
   or through a CONNECT tunnel for https. On failure returns
   0 with a malloc'd message in *error_out. */
static int open_connection(const FreyaUrl *target,
                           const ProxyChoice *proxy, Conn *conn,
                           char **error_out) {
    const char *error = NULL;
    memset(conn, 0, sizeof *conn);
    conn->sock = FREYA_INVALID_SOCKET;
    if (!proxy->use) {
        conn->sock =
            freya_net_connect(target->host, target->port, &error);
        if (conn->sock == FREYA_INVALID_SOCKET) {
            *error_out = dup_error(error);
            return 0;
        }
        return 1;
    }
    conn->sock =
        freya_net_connect(proxy->proxy.host, proxy->proxy.port,
                          &error);
    if (conn->sock == FREYA_INVALID_SOCKET) {
        StrBuf message;
        memset(&message, 0, sizeof message);
        buf_append_text(&message, "proxy connect failed: ");
        buf_append_text(&message, error);
        *error_out = message.failed ? dup_error("out of memory")
                                    : message.data;
        return 0;
    }
    if (!target->is_https) {
        return 1; /* plain proxy: absolute-form request follows */
    }
    {
        StrBuf request;
        char *block = NULL;
        size_t block_length = 0;
        int status = 0;
        memset(&request, 0, sizeof request);
        buf_append_text(&request, "CONNECT ");
        if (target->host_is_ipv6) {
            buf_append_text(&request, "[");
        }
        buf_append_text(&request, target->host);
        if (target->host_is_ipv6) {
            buf_append_text(&request, "]");
        }
        buf_append_text(&request, ":");
        buf_append_int(&request, target->port);
        buf_append_text(&request, " HTTP/1.1\r\nHost: ");
        if (target->host_is_ipv6) {
            buf_append_text(&request, "[");
        }
        buf_append_text(&request, target->host);
        if (target->host_is_ipv6) {
            buf_append_text(&request, "]");
        }
        buf_append_text(&request, ":");
        buf_append_int(&request, target->port);
        buf_append_text(&request, "\r\n");
        if (proxy->auth_value != NULL) {
            buf_append_text(&request, "Proxy-Authorization: ");
            buf_append_text(&request, proxy->auth_value);
            buf_append_text(&request, "\r\n");
        }
        buf_append_text(&request, "\r\n");
        if (request.failed ||
            !freya_net_send_all(conn->sock, request.data,
                                request.length)) {
            free(request.data);
            conn_close(conn);
            *error_out = dup_error("proxy CONNECT send failed");
            return 0;
        }
        free(request.data);
        if (!conn_read_headers(conn, &block, &block_length)) {
            conn_close(conn);
            *error_out = dup_error("proxy CONNECT failed");
            return 0;
        }
        if (block_length >= 12 &&
            memcmp(block, "HTTP/", 5) == 0) {
            const char *space = strchr(block, ' ');
            if (space != NULL && isdigit((unsigned char)space[1]) &&
                isdigit((unsigned char)space[2]) &&
                isdigit((unsigned char)space[3])) {
                status = (space[1] - '0') * 100 +
                         (space[2] - '0') * 10 + (space[3] - '0');
            }
        }
        free(block);
        if (status < 200 || status >= 300) {
            StrBuf message;
            conn_close(conn);
            memset(&message, 0, sizeof message);
            if (status == 407) {
                buf_append_text(&message,
                                "proxy authentication required "
                                "(407)");
            } else if (status != 0) {
                buf_append_text(&message,
                                "proxy CONNECT failed with "
                                "status ");
                buf_append_int(&message, status);
            } else {
                buf_append_text(&message,
                                "proxy CONNECT response is not "
                                "HTTP");
            }
            *error_out = message.failed
                             ? dup_error("out of memory")
                             : message.data;
            return 0;
        }
        return 1;
    }
}

/* Builds the request head and body for one hop. The target
   is origin-form normally and absolute-form for a plain
   HTTP proxy; Proxy-Authorization is added only on that
   plain-proxy hop, never inside a CONNECT tunnel, so proxy
   credentials cannot leak to the origin. */
static char *build_request(const char *method, const FreyaUrl *url,
                           const HeaderList *headers,
                           const char *body, size_t body_length,
                           const ProxyChoice *proxy,
                           size_t *length_out) {
    StrBuf buf;
    size_t i;
    int plain_proxy = proxy->use && !url->is_https;
    memset(&buf, 0, sizeof buf);
    buf_append_text(&buf, method);
    buf_append_text(&buf, " ");
    if (plain_proxy) {
        buf_append_authority(&buf, url, 0);
    }
    buf_append_text(&buf, url->path);
    buf_append_text(&buf, " HTTP/1.1\r\nHost: ");
    if (url->host_is_ipv6) {
        buf_append_text(&buf, "[");
    }
    buf_append_text(&buf, url->host);
    if (url->host_is_ipv6) {
        buf_append_text(&buf, "]");
    }
    if (url->port_explicit) {
        buf_append_text(&buf, ":");
        buf_append_int(&buf, url->port);
    }
    buf_append_text(&buf, "\r\n");
    if (!headers_has(headers, "accept")) {
        buf_append_text(&buf, "Accept: */*\r\n");
    }
    for (i = 0; i < headers->count; i++) {
        buf_append_text(&buf, headers->items[i].name);
        buf_append_text(&buf, ": ");
        buf_append_text(&buf, headers->items[i].value);
        buf_append_text(&buf, "\r\n");
    }
    if (plain_proxy && proxy->auth_value != NULL) {
        buf_append_text(&buf, "Proxy-Authorization: ");
        buf_append_text(&buf, proxy->auth_value);
        buf_append_text(&buf, "\r\n");
    }
    if (body_length > 0 || text_equal_ci(method, "POST") ||
        text_equal_ci(method, "PUT") ||
        text_equal_ci(method, "PATCH")) {
        buf_append_text(&buf, "Content-Length: ");
        buf_append_int(&buf, (long long)body_length);
        buf_append_text(&buf, "\r\n");
    }
    buf_append_text(&buf, "Connection: close\r\n\r\n");
    if (body_length > 0) {
        buf_append(&buf, body, body_length);
    }
    if (buf.failed) {
        free(buf.data);
        return NULL;
    }
    *length_out = buf.length;
    return buf.data;
}

static void fetch_plain(Conn *conn, const char *method,
                        const char *request, size_t request_length,
                        HopResult *hop) {
    char *response = NULL;
    size_t length = 0;
    size_t capacity = 0;
    memset(hop, 0, sizeof *hop);
    /* Pending bytes exist only after CONNECT, which plain
       hops never use; drain them anyway through conn_recv so
       the invariant has one reader. */
    if (!freya_net_send_all(conn->sock, request, request_length)) {
        hop->result.error = dup_error("http send failed");
        return;
    }
    for (;;) {
        int got;
        if (!response_reserve(&response, &capacity, length, 8192)) {
            free(response);
            hop->result.error = dup_error("response is too large");
            return;
        }
        got = conn_recv(conn, response + length, 8192);
        if (got < 0) {
            free(response);
            hop->result.error = dup_error("http read failed");
            return;
        }
        if (got == 0) {
            break;
        }
        length += (size_t)got;
    }
    if (response == NULL) {
        response = copy_range("", 0);
        if (response == NULL) {
            hop->result.error = dup_error("out of memory");
            return;
        }
    }
    response[length] = '\0';
    parse_response(response, length, method, hop);
}

/* ---------------------------------------------------------------- */
/* HTTPS over mbedTLS                                               */

/* Loads trust roots into chain. Returns 1 when at least one
   root parsed. An explicit PEM bundle wins; then
   SSL_CERT_FILE; then the platform store. Verification is
   never weakened when loading fails: the caller turns 0
   into an error. */
static int load_trust_roots(mbedtls_x509_crt *chain,
                            const char *ca_pem) {
    const char *cert_file;
    if (ca_pem != NULL && ca_pem[0] != '\0') {
        /* mbedTLS wants the terminating NUL counted for PEM. */
        return mbedtls_x509_crt_parse(
                   chain, (const unsigned char *)ca_pem,
                   strlen(ca_pem) + 1) == 0;
    }
    cert_file = getenv("SSL_CERT_FILE");
    if (cert_file != NULL && cert_file[0] != '\0') {
        return mbedtls_x509_crt_parse_file(chain, cert_file) >= 0 &&
               chain->raw.p != NULL;
    }
#if defined(_WIN32)
    {
        HCERTSTORE store = CertOpenSystemStoreW(0, L"ROOT");
        PCCERT_CONTEXT context = NULL;
        int loaded = 0;
        if (store == NULL) {
            return 0;
        }
        while ((context = CertEnumCertificatesInStore(
                    store, context)) != NULL) {
            if (mbedtls_x509_crt_parse_der(
                    chain, context->pbCertEncoded,
                    context->cbCertEncoded) == 0) {
                loaded++;
            }
        }
        CertCloseStore(store, 0);
        return loaded > 0;
    }
#else
    {
        static const char *const candidates[] = {
            "/etc/ssl/certs/ca-certificates.crt", /* Debian, Ubuntu */
            "/etc/pki/tls/certs/ca-bundle.crt",   /* Fedora, RHEL */
            "/etc/ssl/cert.pem",                  /* macOS, OpenBSD */
            "/etc/pki/tls/cert.pem",
            "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
            "/usr/local/etc/openssl@3/cert.pem", /* Homebrew */
            "/opt/homebrew/etc/ca-certificates/cert.pem",
        };
        size_t i;
        for (i = 0; i < sizeof candidates / sizeof candidates[0];
             i++) {
            if (mbedtls_x509_crt_parse_file(chain, candidates[i]) >=
                    0 &&
                chain->raw.p != NULL) {
                return 1;
            }
            mbedtls_x509_crt_free(chain);
            mbedtls_x509_crt_init(chain);
        }
        return 0;
    }
#endif
}

static int tls_bio_send(void *context, const unsigned char *data,
                        size_t length) {
    Conn *conn = (Conn *)context;
    int sent;
    if (length > 65536) {
        length = 65536;
    }
    sent = freya_net_send(conn->sock, (const char *)data, length);
    if (sent < 0) {
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return sent;
}

static int tls_bio_recv(void *context, unsigned char *data,
                        size_t length) {
    Conn *conn = (Conn *)context;
    int got = conn_recv(conn, (char *)data, length);
    if (got < 0) {
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    return got;
}

static char *tls_error(const char *what, int code) {
    char detail[128];
    char buffer[256];
    mbedtls_strerror(code, detail, sizeof detail);
    snprintf(buffer, sizeof buffer, "%s: %s", what, detail);
    return dup_error(buffer);
}

static void fetch_tls(Conn *conn, const FreyaUrl *url,
                      const char *method, const char *request,
                      size_t request_length, const char *ca_pem,
                      HopResult *hop) {
    static const char *alpn[] = {"http/1.1", NULL};
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt chain;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    char *response = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int code;

    memset(hop, 0, sizeof *hop);
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_x509_crt_init(&chain);
    mbedtls_ssl_config_init(&config);
    mbedtls_ssl_init(&ssl);

    code = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func,
                                 &entropy,
                                 (const unsigned char *)"freya-https",
                                 11);
    if (code != 0) {
        hop->result.error = tls_error("https rng setup failed", code);
        goto done;
    }
    if (!load_trust_roots(&chain, ca_pem)) {
        hop->result.error = dup_error(
            ca_pem != NULL && ca_pem[0] != '\0'
                ? "https CA bundle did not parse"
                : "https: no system CA roots found; set "
                  "SSL_CERT_FILE or pass an explicit CA bundle "
                  "with std.https_get_ca");
        goto done;
    }
    code = mbedtls_ssl_config_defaults(&config,
                                       MBEDTLS_SSL_IS_CLIENT,
                                       MBEDTLS_SSL_TRANSPORT_STREAM,
                                       MBEDTLS_SSL_PRESET_DEFAULT);
    if (code != 0) {
        hop->result.error = tls_error("https setup failed", code);
        goto done;
    }
    mbedtls_ssl_conf_authmode(&config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&config, &chain, NULL);
    mbedtls_ssl_conf_rng(&config, mbedtls_ctr_drbg_random, &drbg);
    mbedtls_ssl_conf_min_tls_version(&config,
                                     MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_alpn_protocols(&config, alpn);
    code = mbedtls_ssl_setup(&ssl, &config);
    if (code != 0) {
        hop->result.error = tls_error("https setup failed", code);
        goto done;
    }
    /* SNI and the hostname check share the expected name: the
       origin host, also inside a CONNECT tunnel. An IP literal
       is checked against the certificate IP SANs. */
    code = mbedtls_ssl_set_hostname(&ssl, url->host);
    if (code != 0) {
        hop->result.error = tls_error("https setup failed", code);
        goto done;
    }
    mbedtls_ssl_set_bio(&ssl, conn, tls_bio_send, tls_bio_recv,
                        NULL);
    while ((code = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (code != MBEDTLS_ERR_SSL_WANT_READ &&
            code != MBEDTLS_ERR_SSL_WANT_WRITE) {
            uint32_t flags = mbedtls_ssl_get_verify_result(&ssl);
            if (flags != 0 && flags != UINT32_MAX) {
                char verify[256];
                char buffer[384];
                mbedtls_x509_crt_verify_info(verify, sizeof verify,
                                             "", flags);
                snprintf(buffer, sizeof buffer,
                         "https certificate verification failed: %s",
                         verify);
                hop->result.error = dup_error(buffer);
            } else {
                hop->result.error =
                    tls_error("https handshake failed", code);
            }
            goto done;
        }
    }
    if (mbedtls_ssl_get_verify_result(&ssl) != 0) {
        hop->result.error =
            dup_error("https certificate verification failed");
        goto done;
    }
    {
        size_t sent = 0;
        while (sent < request_length) {
            code = mbedtls_ssl_write(
                &ssl, (const unsigned char *)request + sent,
                request_length - sent);
            if (code == MBEDTLS_ERR_SSL_WANT_READ ||
                code == MBEDTLS_ERR_SSL_WANT_WRITE) {
                continue;
            }
            if (code < 0) {
                hop->result.error =
                    tls_error("https send failed", code);
                goto done;
            }
            sent += (size_t)code;
        }
    }
    for (;;) {
        if (!response_reserve(&response, &capacity, length, 8192)) {
            hop->result.error = dup_error("response is too large");
            goto done;
        }
        code = mbedtls_ssl_read(&ssl,
                                (unsigned char *)response + length,
                                8192);
        if (code == MBEDTLS_ERR_SSL_WANT_READ ||
            code == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (code == 0 || code == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            break;
        }
        if (code < 0) {
            hop->result.error = tls_error("https read failed", code);
            goto done;
        }
        length += (size_t)code;
    }
    mbedtls_ssl_close_notify(&ssl);
    if (response == NULL) {
        response = copy_range("", 0);
        if (response == NULL) {
            hop->result.error = dup_error("out of memory");
            goto done;
        }
    }
    response[length] = '\0';
    parse_response(response, length, method, hop);
    response = NULL; /* owned by hop now */
done:
    free(response);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_x509_crt_free(&chain);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
}

/* One hop: choose the proxy, connect, send, read. A 407 on
   a plain-proxy hop is the proxy demanding authentication,
   not an origin response, so it becomes an error here
   rather than a body or a redirect. */
static void fetch_once(const FreyaHttpRequest *request,
                       const FreyaUrl *url, const char *method,
                       const HeaderList *headers, const char *body,
                       size_t body_length, HopResult *hop) {
    ProxyChoice proxy;
    const char *error = NULL;
    Conn conn;
    char *request_text;
    size_t request_length = 0;
    memset(hop, 0, sizeof *hop);
    if (!choose_proxy(request, url, &proxy, &error)) {
        hop->result.error = dup_error(error);
        return;
    }
    if (!open_connection(url, &proxy, &conn, &hop->result.error)) {
        proxy_choice_free(&proxy);
        return;
    }
    request_text = build_request(method, url, headers, body,
                                 body_length, &proxy,
                                 &request_length);
    if (request_text == NULL) {
        conn_close(&conn);
        proxy_choice_free(&proxy);
        hop->result.error = dup_error("out of memory");
        return;
    }
    if (url->is_https) {
        fetch_tls(&conn, url, method, request_text, request_length,
                  request->ca_pem, hop);
    } else {
        fetch_plain(&conn, method, request_text, request_length,
                    hop);
    }
    free(request_text);
    conn_close(&conn);
    if (proxy.use && !url->is_https && hop->status == 407 &&
        hop->result.error == NULL) {
        free(hop->location);
        hop->location = NULL;
        free(hop->result.body);
        hop->result.body = NULL;
        hop->result.body_length = 0;
        hop->result.error =
            dup_error("proxy authentication required (407)");
    }
    proxy_choice_free(&proxy);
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
        !is_token(request->method, strlen(request->method)) ||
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
            !headers_add_line(headers, request->headers[i],
                              error_out)) {
            if (*error_out == NULL) {
                *error_out = "header line is too long";
            }
            headers_free(headers);
            return 0;
        }
    }
    /* Credential shape is validated even when no proxy ends
       up chosen, so a malformed explicit credential is never
       silently ignored. */
    {
        char *auth = proxy_auth_value(request, error_out);
        free(auth);
        if (*error_out != NULL) {
            headers_free(headers);
            return 0;
        }
    }
    if (request->proxy_url != NULL &&
        request->proxy_url[0] != '\0') {
        FreyaUrl proxy;
        if (!parse_proxy(request->proxy_url, 0, &proxy, error_out)) {
            headers_free(headers);
            return 0;
        }
        url_free(&proxy);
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

    result->body = NULL;
    result->body_length = 0;
    result->error = NULL;
    if (!validate_request(request, &headers, &error)) {
        result->error = dup_error(error);
        return;
    }
    current_url = dup_text(request->url);
    method = dup_text(request->method);
    body = copy_range(request->body == NULL ? "" : request->body,
                      request->body_length);
    body_length = request->body_length;
    if (current_url == NULL || method == NULL || body == NULL) {
        result->error = dup_error("out of memory");
        goto done;
    }
    for (;;) {
        FreyaUrl url;
        HopResult hop;
        char *key;
        size_t i;
        int seen = 0;
        if (!parse_url(current_url, &url, &error)) {
            result->error = dup_error(error);
            goto done;
        }
        key = loop_key(method, &url);
        if (key == NULL) {
            url_free(&url);
            result->error = dup_error("out of memory");
            goto done;
        }
        for (i = 0; i < visited_count; i++) {
            if (strcmp(visited[i], key) == 0) {
                seen = 1;
                break;
            }
        }
        if (seen) {
            free(key);
            url_free(&url);
            result->error = dup_error("redirect loop detected");
            goto done;
        }
        {
            char **grown = (char **)realloc(
                visited, (visited_count + 1) * sizeof *grown);
            if (grown == NULL) {
                free(key);
                url_free(&url);
                result->error = dup_error("out of memory");
                goto done;
            }
            visited = grown;
            visited[visited_count++] = key;
        }
        fetch_once(request, &url, method, &headers, body,
                   body_length, &hop);
        if (hop.result.error != NULL) {
            url_free(&url);
            result->error = hop.result.error;
            hop.result.error = NULL;
            hop_free(&hop);
            goto done;
        }
        if (!status_is_redirect(hop.status) ||
            hop.location == NULL || request->max_redirects == 0) {
            /* Final response. max_redirects == 0 is the
               explicit do-not-follow policy: the 3xx body is
               returned like any other. */
            url_free(&url);
            result->body = hop.result.body;
            result->body_length = hop.result.body_length;
            hop.result.body = NULL;
            hop_free(&hop);
            goto done;
        }
        if (followed >= request->max_redirects) {
            StrBuf message;
            url_free(&url);
            hop_free(&hop);
            memset(&message, 0, sizeof message);
            buf_append_text(&message, "too many redirects (max ");
            buf_append_int(&message, request->max_redirects);
            buf_append_text(&message, ")");
            result->error = message.failed
                                ? dup_error("out of memory")
                                : message.data;
            goto done;
        }
        {
            char *next_text =
                resolve_location(&url, hop.location, &error);
            FreyaUrl next;
            int rewrite_to_get = 0;
            if (next_text == NULL) {
                url_free(&url);
                hop_free(&hop);
                result->error = dup_error(error);
                goto done;
            }
            if (!parse_url(next_text, &next, &error)) {
                free(next_text);
                url_free(&url);
                hop_free(&hop);
                result->error = dup_error(error);
                goto done;
            }
            if (url.is_https && !next.is_https &&
                !request->allow_https_downgrade) {
                free(next_text);
                url_free(&next);
                url_free(&url);
                hop_free(&hop);
                result->error = dup_error(
                    "redirect from https to http is rejected; "
                    "pass allow_https_downgrade to opt in");
                goto done;
            }
            if (!same_origin(&url, &next)) {
                headers_remove_if(&headers, header_is_sensitive);
            }
            /* Method rewrite, RFC 9110 section 15.4: 303
               turns any method except HEAD into GET; 301 and
               302 turn POST into GET (the historical user
               agent behavior the RFC permits); 307 and 308
               preserve method and body exactly. A rewrite
               drops the body and its Content-* headers. */
            if (hop.status == 303 &&
                !text_equal_ci(method, "HEAD")) {
                rewrite_to_get = 1;
            } else if ((hop.status == 301 || hop.status == 302) &&
                       text_equal_ci(method, "POST")) {
                rewrite_to_get = 1;
            }
            if (rewrite_to_get) {
                char *get = dup_text("GET");
                if (get == NULL) {
                    free(next_text);
                    url_free(&next);
                    url_free(&url);
                    hop_free(&hop);
                    result->error = dup_error("out of memory");
                    goto done;
                }
                free(method);
                method = get;
                body_length = 0;
                body[0] = '\0';
                headers_remove_if(&headers, header_is_content);
            }
            free(current_url);
            current_url = next_text;
            url_free(&next);
            url_free(&url);
            hop_free(&hop);
            followed++;
        }
    }
done:
    {
        size_t i;
        for (i = 0; i < visited_count; i++) {
            free(visited[i]);
        }
        free(visited);
    }
    free(current_url);
    free(method);
    free(body);
    headers_free(&headers);
    if (result->body == NULL && result->error == NULL) {
        result->error = dup_error("out of memory");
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
    /* A CA bundle with a plain http URL is an error on this
       legacy surface, exactly as before; http_request is the
       surface where a bundle may apply to a later https
       hop. */
    if (ca_pem != NULL && ca_pem[0] != '\0') {
        FreyaUrl url;
        const char *error = NULL;
        if (!parse_url(url_text, &url, &error)) {
            result->body = NULL;
            result->body_length = 0;
            result->error = dup_error(error);
            return;
        }
        if (!url.is_https) {
            url_free(&url);
            result->body = NULL;
            result->body_length = 0;
            result->error =
                dup_error("a CA bundle only applies to https:// "
                          "URLs");
            return;
        }
        url_free(&url);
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
    memset(request, 0, sizeof *request);
}

/* Argument order, shared by std.http_request and
   std.async_http_request and documented in
   docs/stdlib/https.md:
     0 method, 1 url, 2 headers (string[]), 3 body,
     4 max_redirects, 5 allow_https_downgrade, 6 ca_pem,
     7 proxy_url, 8 proxy_username, 9 proxy_password,
     10 use_env_proxy. */
#define FREYA_HTTP_REQUEST_ARGC 11

int freya_http_request_from_values(FreyaValue *args, size_t argc,
                                   FreyaHttpRequest *out,
                                   const char **error_out) {
    size_t i;
    memset(out, 0, sizeof *out);
    *error_out = NULL;
    if (argc != FREYA_HTTP_REQUEST_ARGC) {
        *error_out = "http_request argument count is invalid";
        return 0;
    }
    out->method = freya_net_string_copy(args[0]);
    out->url = freya_net_string_copy(args[1]);
    if (args[2].kind == FREYA_TYPE_ARRAY) {
        out->header_count = args[2].array->length;
        if (out->header_count > 0) {
            out->headers = (char **)calloc(out->header_count,
                                           sizeof *out->headers);
            if (out->headers == NULL) {
                *error_out = "out of memory";
                goto fail;
            }
            for (i = 0; i < out->header_count; i++) {
                out->headers[i] =
                    freya_net_string_copy(args[2].array->items[i]);
                if (out->headers[i] == NULL) {
                    *error_out = "header is not valid text";
                    goto fail;
                }
            }
        }
    }
    if (args[3].kind == FREYA_TYPE_STRING) {
        /* The body is bytes: embedded NULs are data here,
           unlike every other field. */
        out->body = copy_range(args[3].string->data,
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
    if (out->method == NULL || out->url == NULL ||
        args[2].kind != FREYA_TYPE_ARRAY || out->body == NULL ||
        out->ca_pem == NULL || out->proxy_url == NULL ||
        out->proxy_username == NULL ||
        out->proxy_password == NULL) {
        *error_out = "http_request argument is not valid text";
        goto fail;
    }
    return 1;
fail:
    freya_http_request_free(out);
    return 0;
}

static FreyaValue http_result_value(FreyaVm *vm, size_t enum_index,
                                    FreyaHttpResult *result) {
    FreyaValue value;
    if (result->error != NULL) {
        value = freya_net_err(vm, enum_index, result->error);
        free(result->error);
        result->error = NULL;
        return value;
    }
    value = freya_vm_result_value(
        vm, enum_index, 1,
        freya_value_string(result->body, result->body_length));
    free(result->body);
    result->body = NULL;
    return value;
}

FreyaValue freya_vm_http_call(FreyaVm *vm, FreyaStdFn id,
                              size_t argc, size_t enum_index,
                              FreyaValue *args, FreyaSpan span) {
    size_t i;
    (void)span;
    if (id == FREYA_STD_HTTP_REQUEST) {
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
        return http_result_value(vm, enum_index, &result);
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
            !range_equal_ci(url, strlen(url) < 8 ? strlen(url) : 8,
                            "https://")) {
            free(url);
            free(ca);
            return freya_net_err(
                vm, enum_index,
                "https_get requires an https:// URL; use "
                "std.http_get for plain HTTP");
        }
        freya_vm_http_get_url(url, ca, &result);
        free(url);
        free(ca);
        return http_result_value(vm, enum_index, &result);
    }
}
