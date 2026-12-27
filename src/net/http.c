#define _POSIX_C_SOURCE 200809L

#include "net/http_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* HTTP/HTTPS client API shape: https::get_any_scheme,
 * https::get, https.get_ca, https.request, and
 * https.request_full.
 *
 * libcurl owns HTTP transfer semantics end to end (see
 * http_curl.c); this file owns only what is Freya's: the
 * argument shape and its validation, the legacy get
 * surface, and execution into the libcurl wrapper. There
 * is no Freya-side redirect, cookie, proxy, authentication,
 * content-encoding, or URL-parsing implementation. */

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

int freya_http_headers_has(const HeaderList *list, const char *name) {
    size_t i;
    for (i = 0; i < list->count; i++) {
        if (freya_http_text_equal_ci(list->items[i].name, name)) {
            return 1;
        }
    }
    return 0;
}

/* Validates the accepted-coding list shape. Decoding is
   libcurl's; this only keeps a coding the client cannot
   decode from being named as accepted. */
static int accept_encoding_shape_ok(const char *text) {
    const char *at = text;
    if (text == NULL) {
        return 1;
    }
    while (*at != '\0') {
        const char *comma = strchr(at, ',');
        size_t length = comma == NULL ? strlen(at)
                                      : (size_t)(comma - at);
        while (length > 0 && (at[0] == ' ' || at[0] == '\t')) {
            at++;
            length--;
        }
        while (length > 0 &&
               (at[length - 1] == ' ' || at[length - 1] == '\t')) {
            length--;
        }
        if (length > 0 &&
            !freya_http_range_equal_ci(at, length, "gzip") &&
            !freya_http_range_equal_ci(at, length, "x-gzip") &&
            !freya_http_range_equal_ci(at, length, "deflate") &&
            !freya_http_range_equal_ci(at, length, "br") &&
            !freya_http_range_equal_ci(at, length, "identity")) {
            return 0;
        }
        if (comma == NULL) {
            break;
        }
        at = comma + 1;
    }
    return 1;
}

/* Credential shape is validated even when no proxy ends up
   chosen, so a malformed explicit credential is never
   silently ignored. libcurl builds the wire credential. */
static int credentials_shape_ok(const FreyaHttpRequest *request,
                                const char **error_out) {
    size_t i;
    if (request->proxy_username == NULL ||
        request->proxy_username[0] == '\0') {
        if (request->proxy_password != NULL &&
            request->proxy_password[0] != '\0') {
            *error_out = "proxy_password requires proxy_username";
            return 0;
        }
        return 1;
    }
    for (i = 0; request->proxy_username[i] != '\0'; i++) {
        unsigned char c =
            (unsigned char)request->proxy_username[i];
        if (c == ':' || c < ' ' || c == 0x7f) {
            *error_out = "proxy_username must not contain ':' "
                         "or control bytes";
            return 0;
        }
    }
    if (request->proxy_password != NULL) {
        for (i = 0; request->proxy_password[i] != '\0'; i++) {
            unsigned char c =
                (unsigned char)request->proxy_password[i];
            if (c < ' ' || c == 0x7f) {
                *error_out = "proxy_password must not contain "
                             "control bytes";
                return 0;
            }
        }
    }
    return 1;
}

/* Validates everything that does not depend on the transfer,
   before any socket opens, and parses the caller's headers.
   URL and proxy strings are validated through libcurl's URL
   parser in the wrapper. */
static int validate_request(const FreyaHttpRequest *request,
                            HeaderList *headers,
                            const char **error_out) {
    size_t i;
    memset(headers, 0, sizeof *headers);
    *error_out = NULL;
    if (request->method == NULL ||
        !freya_http_is_token(request->method,
                             strlen(request->method)) ||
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
            strlen(request->headers[i]) >
                FREYA_HTTP_HEADER_LIMIT ||
            !freya_http_headers_add_line(headers,
                                         request->headers[i],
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
    if (!accept_encoding_shape_ok(request->accept_encoding)) {
        *error_out = "accept_encoding must list gzip, deflate, "
                     "br, or identity";
        freya_http_headers_free(headers);
        return 0;
    }
    if (!request->use_cookie_jar &&
        request->cookie_jar_count > 0) {
        *error_out = "cookie jar entries require the cookie "
                     "jar opt-in";
        freya_http_headers_free(headers);
        return 0;
    }
    if (request->use_cookie_jar &&
        request->cookie_jar_count > 256) {
        *error_out = "cookie jar has too many entries";
        freya_http_headers_free(headers);
        return 0;
    }
    if (!credentials_shape_ok(request, error_out)) {
        freya_http_headers_free(headers);
        return 0;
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
        int kind = -1;
        int is_https_proxy = 0;
        int is_socks;
        if (!freya_http_check_proxy(request->proxy_url, 0, &kind,
                                    &is_https_proxy,
                                    error_out)) {
            freya_http_headers_free(headers);
            return 0;
        }
        /* CURLPROXY_SOCKS5 and CURLPROXY_SOCKS5_HOSTNAME;
           the wrapper renders the kind as int. */
        is_socks = kind == 5 || kind == 7;
        if (request->allow_ntlm_proxy_auth && is_socks) {
            *error_out = "allow_ntlm_proxy_auth requires an "
                         "http:// or https:// proxy";
            freya_http_headers_free(headers);
            return 0;
        }
        if (is_socks &&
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

/* The wrapper's prepare entry (http_curl.c), declared
   here because the timing and header shapes it takes are
   internal: validates nothing, maps the explicit policy
   to libcurl options, and returns a transfer ready to
   drive or a final Failure in result. */
int freya_http_transfer_prepare(const FreyaHttpRequest *request,
                                const HttpTiming *timing,
                                const HeaderList *headers,
                                FreyaHttpTransfer **transfer_out,
                                FreyaHttpResult *result);

int freya_http_request_begin(const FreyaHttpRequest *request,
                             FreyaHttpTransfer **transfer_out,
                             FreyaHttpResult *result) {
    HeaderList headers;
    const char *error = NULL;
    HttpTiming timing;
    int begun;

    *transfer_out = NULL;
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
        return 0;
    }
    begun = freya_http_transfer_prepare(request, &timing,
                                        &headers, transfer_out,
                                        result);
    freya_http_headers_free(&headers);
    if (!begun && result->error == NULL) {
        result->error = freya_http_dup_error("out of memory");
    }
    return begun;
}

void freya_http_request_execute(const FreyaHttpRequest *request,
                                FreyaHttpResult *result) {
    FreyaHttpTransfer *transfer = NULL;
    if (!freya_http_request_begin(request, &transfer, result)) {
        return;
    }
    freya_http_transfer_run_sync(transfer, result);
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
        int is_https = 0;
        char *host = NULL;
        int port = 0;
        const char *error = NULL;
        if (!freya_http_check_url(url_copy, &is_https, &host,
                                  &port, &error)) {
            result->error = freya_http_dup_error(error);
            free(url_copy);
            free(ca_copy);
            return;
        }
        free(host);
        if (!is_https) {
            result->error = freya_http_dup_error(
                "a CA bundle only applies to https:// URLs");
            free(url_copy);
            free(ca_copy);
            return;
        }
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
