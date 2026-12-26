#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Owned-string helpers, URL parsing and redirect
 * resolution, and request header validation. See
 * http_internal.h for the invariants each type carries. */

/* ---------------------------------------------------------------- */
/* Small owned-string helpers                                       */

char *freya_http_copy_range(const char *start, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}

char *freya_http_dup_text(const char *text) {
    return freya_http_copy_range(text, strlen(text));
}

char *freya_http_dup_error(const char *message) {
    return freya_http_dup_text(message);
}

/* Growable byte buffer for request construction. Invariant:
   data is NULL or NUL-terminated at length, and failed is
   sticky so callers check once at the end. */

void freya_http_buf_append(StrBuf *buf, const char *data, size_t length) {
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

void freya_http_buf_append_text(StrBuf *buf, const char *text) {
    freya_http_buf_append(buf, text, strlen(text));
}

void freya_http_buf_append_integer(StrBuf *buf, long long value) {
    char digits[32];
    snprintf(digits, sizeof digits, "%lld", value);
    freya_http_buf_append_text(buf, digits);
}

int freya_http_text_equal_ci(const char *left, const char *right) {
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

int freya_http_range_equal_ci(const char *left, size_t length,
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
int freya_http_is_token(const char *text, size_t length) {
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

void freya_http_url_free(FreyaUrl *url) {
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
int freya_http_parse_url(const char *url, FreyaUrl *out,
                     const char **error_out) {
    const char *cursor;
    const char *authority_end;
    const char *path_start;
    memset(out, 0, sizeof *out);
    if (freya_http_range_equal_ci(url, strlen(url) < 8 ? strlen(url) : 8,
                       "https://") &&
        strlen(url) >= 8) {
        out->is_https = 1;
        out->port = 443;
        cursor = url + 8;
    } else if (strlen(url) >= 7 &&
               freya_http_range_equal_ci(url, 7, "http://")) {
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
        out->host = freya_http_copy_range(cursor + 1,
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
        out->host = freya_http_copy_range(cursor, (size_t)(host_end - cursor));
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
        out->path = freya_http_copy_range("/", 1);
    } else if (*path_start == '?') {
        size_t query_length = strcspn(path_start, "#");
        out->path = (char *)malloc(query_length + 2);
        if (out->path != NULL) {
            out->path[0] = '/';
            memcpy(out->path + 1, path_start, query_length);
            out->path[query_length + 1] = '\0';
        }
    } else {
        out->path = freya_http_copy_range(path_start, strcspn(path_start, "#"));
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
    freya_http_url_free(out);
    return 0;
}

/* Renders scheme://authority for url, with the port only
   when it was explicit or always_port is set. */
void freya_http_buf_append_authority(StrBuf *buf, const FreyaUrl *url,
                                 int always_port) {
    freya_http_buf_append_text(buf, url->is_https ? "https://" : "http://");
    if (url->host_is_ipv6) {
        freya_http_buf_append_text(buf, "[");
    }
    freya_http_buf_append_text(buf, url->host);
    if (url->host_is_ipv6) {
        freya_http_buf_append_text(buf, "]");
    }
    if (always_port || url->port_explicit) {
        freya_http_buf_append_text(buf, ":");
        freya_http_buf_append_integer(buf, url->port);
    }
}

static char *url_render(const FreyaUrl *url) {
    StrBuf buf;
    memset(&buf, 0, sizeof buf);
    freya_http_buf_append_authority(&buf, url, 0);
    freya_http_buf_append_text(&buf, url->path);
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
int freya_http_same_origin(const FreyaUrl *left, const FreyaUrl *right) {
    return left->is_https == right->is_https &&
           left->port == right->port &&
           freya_http_text_equal_ci(left->host, right->host);
}

/* Loop identity: method plus normalized URL (lowercase host,
   effective port always present). The method is part of the
   key because a 303 from POST /submit to GET /submit is a
   legitimate hop, while GET to the same GET is a loop. */
char *freya_http_loop_key(const char *method, const FreyaUrl *url) {
    StrBuf buf;
    size_t i;
    memset(&buf, 0, sizeof buf);
    freya_http_buf_append_text(&buf, method);
    freya_http_buf_append_text(&buf, " ");
    freya_http_buf_append_text(&buf, url->is_https ? "https://" : "http://");
    for (i = 0; url->host[i] != '\0'; i++) {
        char lowered = (char)tolower((unsigned char)url->host[i]);
        freya_http_buf_append(&buf, &lowered, 1);
    }
    freya_http_buf_append_text(&buf, ":");
    freya_http_buf_append_integer(&buf, url->port);
    freya_http_buf_append_text(&buf, url->path);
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
char *freya_http_resolve_location(const FreyaUrl *base,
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
                    if ((i == 4 && freya_http_range_equal_ci(location, 4,
                                                  "http")) ||
                        (i == 5 && freya_http_range_equal_ci(location, 5,
                                                  "https"))) {
                        return freya_http_copy_range(location, length);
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
        freya_http_buf_append_text(&buf, base->is_https ? "https:" : "http:");
        freya_http_buf_append(&buf, location, length);
    } else if (location[0] == '/') {
        char *path = freya_http_copy_range(location, length);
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
        freya_http_buf_append_authority(&buf, base, 0);
        freya_http_buf_append_text(&buf, path);
        if (query != NULL) {
            freya_http_buf_append_text(&buf, "?");
            freya_http_buf_append_text(&buf, query + 1);
        }
        free(path);
    } else if (location[0] == '?') {
        const char *base_query = strchr(base->path, '?');
        freya_http_buf_append_authority(&buf, base, 0);
        freya_http_buf_append(&buf, base->path,
                   base_query == NULL
                       ? strlen(base->path)
                       : (size_t)(base_query - base->path));
        freya_http_buf_append(&buf, location, length);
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
        freya_http_buf_append_authority(&buf, base, 0);
        freya_http_buf_append_text(&buf, merged);
        if (query != NULL) {
            freya_http_buf_append_text(&buf, "?");
            freya_http_buf_append_text(&buf, query + 1);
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


void freya_http_headers_free(HeaderList *list) {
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
        if (freya_http_text_equal_ci(name, reserved[i])) {
            return 1;
        }
    }
    return 0;
}

int freya_http_header_is_sensitive(const char *name) {
    return freya_http_text_equal_ci(name, "authorization") ||
           freya_http_text_equal_ci(name, "cookie") ||
           freya_http_text_equal_ci(name, "cookie2");
}

/* Parses one "Name: value" line into the list. */
int freya_http_headers_add_line(HeaderList *list, const char *line,
                            const char **error_out) {
    const char *colon = strchr(line, ':');
    const char *value;
    const char *value_end;
    char *name;
    char *value_copy;
    size_t i;
    if (colon == NULL || !freya_http_is_token(line, (size_t)(colon - line))) {
        *error_out = "header must be a \"Name: value\" line with a "
                     "token name";
        return 0;
    }
    name = freya_http_copy_range(line, (size_t)(colon - line));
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
    value_copy = freya_http_copy_range(value, (size_t)(value_end - value));
    if (value_copy == NULL || !headers_push(list, name, value_copy)) {
        free(name);
        free(value_copy);
        *error_out = "out of memory";
        return 0;
    }
    return 1;
}

/* Removes every header whose name matches predicate. */
void freya_http_headers_remove_if(HeaderList *list,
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

int freya_http_header_is_content(const char *name) {
    return freya_http_range_equal_ci(name, strlen(name) < 8 ? strlen(name) : 8,
                          "content-") &&
           strlen(name) >= 8;
}

int freya_http_headers_has(const HeaderList *list, const char *name) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (freya_http_text_equal_ci(list->items[i].name, name)) {
            return 1;
        }
    }
    return 0;
}
