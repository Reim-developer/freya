#define _POSIX_C_SOURCE 200809L

#include "vm/net.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <wincrypt.h>
#else
#include <netdb.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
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

/* TCP handles and the HTTP/HTTPS GET client.
 *
 * Sockets are small integer handles into a process table;
 * closing twice is a no-op and a stale handle is an Err, never
 * a crash. The table is process-wide (not per VM) because a
 * handle is just an int in Freya code and may be passed between
 * VMs on one thread; it is not synchronized, matching the rest
 * of the std surface, so concurrent VMs on several threads must
 * not share handles.
 *
 * The GET client speaks HTTP/1.1 with "Connection: close",
 * decodes chunked transfer encoding, honors Content-Length,
 * caps the response at 64 MiB, and times out after 30 seconds
 * of socket inactivity. Redirects are not followed: the body of
 * the 3xx response is returned like any other, so callers see
 * exactly what the server sent. HTTPS runs over mbedTLS with
 * certificate verification always required (see net.h); the
 * hostname is checked against the certificate and sent as SNI.
 */

#define FREYA_SOCKET_TABLE_SIZE 64
#define FREYA_HTTP_RESPONSE_LIMIT (64u * 1024u * 1024u)
#define FREYA_HTTP_TIMEOUT_MS 30000

#if defined(_WIN32)
typedef SOCKET FreyaSocket;
#define FREYA_INVALID_SOCKET INVALID_SOCKET
#else
typedef int FreyaSocket;
#define FREYA_INVALID_SOCKET (-1)
#endif

static FreyaSocket socket_table[FREYA_SOCKET_TABLE_SIZE];
static int socket_table_ready;

static void close_socket(FreyaSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

static int net_init(void) {
#if defined(_WIN32)
    static int started;
    if (!started) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            return 0;
        }
        started = 1;
    }
#else
    /* A peer that aborts mid-handshake or mid-write must surface
       as an Err, not kill the process with SIGPIPE. */
    signal(SIGPIPE, SIG_IGN);
#endif
    return 1;
}

static void socket_table_init(void) {
    size_t i;
    if (socket_table_ready) {
        return;
    }
    for (i = 0; i < FREYA_SOCKET_TABLE_SIZE; i++) {
        socket_table[i] = FREYA_INVALID_SOCKET;
    }
    socket_table_ready = 1;
}

/* Stores sock and returns its 1-based handle, or 0 when the
   table is full. On 0 the caller still owns sock. */
static int socket_store(FreyaSocket sock) {
    size_t i;
    socket_table_init();
    for (i = 0; i < FREYA_SOCKET_TABLE_SIZE; i++) {
        if (socket_table[i] == FREYA_INVALID_SOCKET) {
            socket_table[i] = sock;
            return (int)i + 1;
        }
    }
    return 0;
}

static FreyaSocket socket_lookup(int64_t handle) {
    if (handle < 1 || handle > FREYA_SOCKET_TABLE_SIZE ||
        !socket_table_ready) {
        return FREYA_INVALID_SOCKET;
    }
    return socket_table[handle - 1];
}

static void socket_forget(int64_t handle) {
    if (handle >= 1 && handle <= FREYA_SOCKET_TABLE_SIZE &&
        socket_table_ready) {
        socket_table[handle - 1] = FREYA_INVALID_SOCKET;
    }
}

static void socket_set_timeouts(FreyaSocket sock, int timeout_ms) {
#if defined(_WIN32)
    DWORD value = (DWORD)timeout_ms;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&value,
               sizeof value);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char *)&value,
               sizeof value);
#else
    struct timeval value;
    value.tv_sec = timeout_ms / 1000;
    value.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof value);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &value, sizeof value);
#endif
}

/* Connects to host:port, trying every resolved address.
   Returns the connected socket or FREYA_INVALID_SOCKET with a
   static error message in *error_out. */
static FreyaSocket connect_to(const char *host, int port,
                              const char **error_out) {
    char port_text[16];
    struct addrinfo hints;
    struct addrinfo *addresses = NULL;
    struct addrinfo *at;
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    if (!net_init()) {
        *error_out = "cannot initialize networking";
        return FREYA_INVALID_SOCKET;
    }
    snprintf(port_text, sizeof port_text, "%d", port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_text, &hints, &addresses) != 0) {
        *error_out = "cannot resolve host";
        return FREYA_INVALID_SOCKET;
    }
    for (at = addresses; at != NULL; at = at->ai_next) {
        sock = socket(at->ai_family, at->ai_socktype, at->ai_protocol);
        if (sock == FREYA_INVALID_SOCKET) {
            continue;
        }
        socket_set_timeouts(sock, FREYA_HTTP_TIMEOUT_MS);
        if (connect(sock, at->ai_addr, (int)at->ai_addrlen) == 0) {
            break;
        }
        close_socket(sock);
        sock = FREYA_INVALID_SOCKET;
    }
    freeaddrinfo(addresses);
    if (sock == FREYA_INVALID_SOCKET) {
        *error_out = "connect failed";
    }
    return sock;
}

static int send_all(FreyaSocket sock, const char *data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        int chunk = (int)send(sock, data + sent,
                              (int)(length - sent), 0);
        if (chunk <= 0) {
            return 0;
        }
        sent += (size_t)chunk;
    }
    return 1;
}

/* ---------------------------------------------------------------- */
/* URL parsing                                                      */

/* A parsed http/https URL. All fields point into the caller's
   URL copy except host/path, which are malloc'd. Invariants:
   port is 1..65535, host is non-empty and bracket-free (an IPv6
   literal loses its brackets; host_is_ipv6 remembers them for
   the Host header), path starts with '/' and carries the query
   string, and no field contains whitespace or control bytes, so
   nothing here can inject a header line. */
typedef struct {
    int is_https;
    int host_is_ipv6;
    int port;
    int port_explicit;
    char *host;
    char *path;
} FreyaUrl;

static char *copy_range(const char *start, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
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

/* Parses url into out. Returns 1 on success; on failure returns
   0 with a static message in *error_out and out left clean. */
static int parse_url(const char *url, FreyaUrl *out,
                     const char **error_out) {
    const char *cursor;
    const char *authority_end;
    const char *path_start;
    memset(out, 0, sizeof *out);
    if (strncmp(url, "https://", 8) == 0) {
        out->is_https = 1;
        out->port = 443;
        cursor = url + 8;
    } else if (strncmp(url, "http://", 7) == 0) {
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
    free(out->host);
    free(out->path);
    memset(out, 0, sizeof *out);
    return 0;
}

static void url_free(FreyaUrl *url) {
    free(url->host);
    free(url->path);
    memset(url, 0, sizeof *url);
}

/* ---------------------------------------------------------------- */
/* HTTP response                                                    */

static char *dup_error(const char *message) {
    return copy_range(message, strlen(message));
}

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
        while (line_end + 1 < end &&
               !(line_end[0] == '\r' && line_end[1] == '\n')) {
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

/* Decodes a chunked body in place. Returns the decoded length,
   or (size_t)-1 on a malformed chunk stream. Chunk extensions
   are skipped; trailers after the zero chunk are ignored. */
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

/* Turns a complete raw response into the body. Takes ownership
   of response in all cases. */
static void response_body(char *response, size_t length,
                          FreyaHttpResult *result) {
    char *headers_end = NULL;
    const char *value;
    size_t value_length;
    size_t i;
    if (length < 12 || memcmp(response, "HTTP/", 5) != 0) {
        free(response);
        result->error = dup_error("response is not HTTP");
        return;
    }
    for (i = 0; i + 3 < length; i++) {
        if (memcmp(response + i, "\r\n\r\n", 4) == 0) {
            headers_end = response + i;
            break;
        }
    }
    if (headers_end == NULL) {
        free(response);
        result->error = dup_error("response headers are incomplete");
        return;
    }
    {
        char *body = headers_end + 4;
        size_t body_length = length - (size_t)(body - response);
        if (find_header(response, headers_end,
                        "transfer-encoding", &value, &value_length) &&
            value_contains_token(value, value_length, "chunked")) {
            body_length = decode_chunked(body, body_length);
            if (body_length == (size_t)-1) {
                free(response);
                result->error =
                    dup_error("response chunked body is malformed");
                return;
            }
        } else if (find_header(response, headers_end,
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
                result->error =
                    dup_error("response Content-Length is invalid");
                return;
            }
            if (declared < body_length) {
                body_length = declared;
            }
        }
        memmove(response, body, body_length);
        response[body_length] = '\0';
        result->body = response;
        result->body_length = body_length;
    }
}

/* Grows *buffer so it can hold length + extra + 1 bytes.
   Returns 0 on allocation failure or past the response cap. */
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

static char *build_request(const FreyaUrl *url) {
    size_t host_length = strlen(url->host);
    size_t path_length = strlen(url->path);
    size_t capacity = path_length + host_length + 128;
    char *request = (char *)malloc(capacity);
    if (request == NULL) {
        return NULL;
    }
    if (url->port_explicit) {
        snprintf(request, capacity,
                 "GET %s HTTP/1.1\r\nHost: %s%s%s:%d\r\n"
                 "Accept: */*\r\nConnection: close\r\n\r\n",
                 url->path, url->host_is_ipv6 ? "[" : "", url->host,
                 url->host_is_ipv6 ? "]" : "", url->port);
    } else {
        snprintf(request, capacity,
                 "GET %s HTTP/1.1\r\nHost: %s%s%s\r\n"
                 "Accept: */*\r\nConnection: close\r\n\r\n",
                 url->path, url->host_is_ipv6 ? "[" : "", url->host,
                 url->host_is_ipv6 ? "]" : "");
    }
    return request;
}

static void http_get_plain(const FreyaUrl *url,
                           FreyaHttpResult *result) {
    const char *error = NULL;
    FreyaSocket sock = connect_to(url->host, url->port, &error);
    char *request;
    char *response = NULL;
    size_t length = 0;
    size_t capacity = 0;
    if (sock == FREYA_INVALID_SOCKET) {
        result->error = dup_error(error);
        return;
    }
    request = build_request(url);
    if (request == NULL || !send_all(sock, request, strlen(request))) {
        free(request);
        close_socket(sock);
        result->error = dup_error(request == NULL
                                      ? "out of memory"
                                      : "http send failed");
        return;
    }
    free(request);
    for (;;) {
        int got;
        if (!response_reserve(&response, &capacity, length, 8192)) {
            free(response);
            close_socket(sock);
            result->error = dup_error("response is too large");
            return;
        }
        got = (int)recv(sock, response + length, 8192, 0);
        if (got < 0) {
            free(response);
            close_socket(sock);
            result->error = dup_error("http read failed");
            return;
        }
        if (got == 0) {
            break;
        }
        length += (size_t)got;
    }
    close_socket(sock);
    if (response == NULL) {
        response = copy_range("", 0);
        if (response == NULL) {
            result->error = dup_error("out of memory");
            return;
        }
    }
    response[length] = '\0';
    response_body(response, length, result);
}

/* ---------------------------------------------------------------- */
/* HTTPS over mbedTLS                                               */

/* Loads trust roots into chain. Returns 1 when at least one
   root parsed. An explicit PEM bundle wins; then SSL_CERT_FILE;
   then the platform store. Verification is never weakened when
   loading fails: the caller turns 0 into an error. */
static int load_trust_roots(mbedtls_x509_crt *chain,
                            const char *ca_pem) {
    const char *cert_file;
    if (ca_pem != NULL) {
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
        HCERTSTORE store =
            CertOpenSystemStoreW(0, L"ROOT");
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
    FreyaSocket sock = *(FreyaSocket *)context;
    int sent = (int)send(sock, (const char *)data, (int)length, 0);
    if (sent < 0) {
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    return sent;
}

static int tls_bio_recv(void *context, unsigned char *data,
                        size_t length) {
    FreyaSocket sock = *(FreyaSocket *)context;
    int got = (int)recv(sock, (char *)data, (int)length, 0);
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

static void https_get_tls(const FreyaUrl *url, const char *ca_pem,
                          FreyaHttpResult *result) {
    static const char *alpn[] = {"http/1.1", NULL};
    const char *error = NULL;
    FreyaSocket sock;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_x509_crt chain;
    mbedtls_ssl_config config;
    mbedtls_ssl_context ssl;
    char *request = NULL;
    char *response = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int code;

    sock = connect_to(url->host, url->port, &error);
    if (sock == FREYA_INVALID_SOCKET) {
        result->error = dup_error(error);
        return;
    }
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
        result->error = tls_error("https rng setup failed", code);
        goto done;
    }
    if (!load_trust_roots(&chain, ca_pem)) {
        result->error = dup_error(
            ca_pem != NULL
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
        result->error = tls_error("https setup failed", code);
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
        result->error = tls_error("https setup failed", code);
        goto done;
    }
    /* SNI and the hostname check share the expected name; an IP
       literal is checked against the certificate IP SANs. */
    code = mbedtls_ssl_set_hostname(&ssl, url->host);
    if (code != 0) {
        result->error = tls_error("https setup failed", code);
        goto done;
    }
    mbedtls_ssl_set_bio(&ssl, &sock, tls_bio_send, tls_bio_recv,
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
                result->error = dup_error(buffer);
            } else {
                result->error =
                    tls_error("https handshake failed", code);
            }
            goto done;
        }
    }
    if (mbedtls_ssl_get_verify_result(&ssl) != 0) {
        result->error =
            dup_error("https certificate verification failed");
        goto done;
    }
    request = build_request(url);
    if (request == NULL) {
        result->error = dup_error("out of memory");
        goto done;
    }
    {
        size_t sent = 0;
        size_t total = strlen(request);
        while (sent < total) {
            code = mbedtls_ssl_write(
                &ssl, (const unsigned char *)request + sent,
                total - sent);
            if (code == MBEDTLS_ERR_SSL_WANT_READ ||
                code == MBEDTLS_ERR_SSL_WANT_WRITE) {
                continue;
            }
            if (code < 0) {
                result->error = tls_error("https send failed", code);
                goto done;
            }
            sent += (size_t)code;
        }
    }
    for (;;) {
        if (!response_reserve(&response, &capacity, length, 8192)) {
            result->error = dup_error("response is too large");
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
            result->error = tls_error("https read failed", code);
            goto done;
        }
        length += (size_t)code;
    }
    mbedtls_ssl_close_notify(&ssl);
    if (response == NULL) {
        response = copy_range("", 0);
        if (response == NULL) {
            result->error = dup_error("out of memory");
            goto done;
        }
    }
    response[length] = '\0';
    response_body(response, length, result);
    response = NULL; /* owned by result now */
done:
    free(request);
    free(response);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_x509_crt_free(&chain);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
    close_socket(sock);
}

void freya_vm_http_get_url(const char *url_text, const char *ca_pem,
                           FreyaHttpResult *result) {
    FreyaUrl url;
    const char *error = NULL;
    result->body = NULL;
    result->body_length = 0;
    result->error = NULL;
    if (!parse_url(url_text, &url, &error)) {
        result->error = dup_error(error);
        return;
    }
    if (url.is_https) {
        https_get_tls(&url, ca_pem, result);
    } else if (ca_pem != NULL) {
        result->error =
            dup_error("a CA bundle only applies to https:// URLs");
    } else {
        http_get_plain(&url, result);
    }
    url_free(&url);
    if (result->body == NULL && result->error == NULL) {
        result->error = dup_error("out of memory");
    }
}

/* ---------------------------------------------------------------- */
/* Freya std dispatch                                               */

static FreyaValue net_err(FreyaVm *vm, size_t enum_index,
                          const char *message) {
    return freya_vm_result_value(vm, enum_index, 0,
                      freya_value_string(message, strlen(message)));
}

/* NUL-terminated copy of a Freya string; embedded NUL bytes make
   it NULL, since a host or URL with one is never valid here. */
static char *string_copy(FreyaValue value) {
    if (memchr(value.string->data, '\0', value.string->length) !=
        NULL) {
        return NULL;
    }
    return copy_range(value.string->data, value.string->length);
}

static FreyaValue http_get_value(FreyaVm *vm, size_t enum_index,
                                 FreyaValue url_value,
                                 FreyaValue *ca_value,
                                 int require_https) {
    char *url = string_copy(url_value);
    char *ca = ca_value == NULL ? NULL : string_copy(*ca_value);
    FreyaHttpResult result;
    FreyaValue value;
    freya_value_release(url_value);
    if (ca_value != NULL) {
        freya_value_release(*ca_value);
    }
    if (url == NULL || (ca_value != NULL && ca == NULL)) {
        free(url);
        free(ca);
        return net_err(vm, enum_index, "URL is not valid text");
    }
    if (require_https && strncmp(url, "https://", 8) != 0) {
        free(url);
        free(ca);
        return net_err(vm, enum_index,
                       "https_get requires an https:// URL; use "
                       "std.http_get for plain HTTP");
    }
    freya_vm_http_get_url(url, ca, &result);
    free(url);
    free(ca);
    if (result.error != NULL) {
        value = freya_vm_result_value(
            vm, enum_index, 0,
            freya_value_string(result.error, strlen(result.error)));
        free(result.error);
        return value;
    }
    value = freya_vm_result_value(
        vm, enum_index, 1,
        freya_value_string(result.body, result.body_length));
    free(result.body);
    return value;
}

FreyaValue freya_vm_net_call(FreyaVm *vm, FreyaStdFn id,
                             size_t enum_index, FreyaValue *args,
                             FreyaSpan span) {
    net_init();
    if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                 "std networking")) {
        size_t i;
        size_t argc = id == FREYA_STD_TCP_CONNECT ||
                              id == FREYA_STD_TCP_READ ||
                              id == FREYA_STD_TCP_WRITE ||
                              id == FREYA_STD_HTTPS_GET_CA
                          ? 2
                          : 1;
        for (i = 0; i < argc; i++) {
            freya_value_release(args[i]);
        }
        return freya_value_void();
    }
    switch (id) {
    case FREYA_STD_TCP_CONNECT: {
        char *host = string_copy(args[0]);
        int64_t port = args[1].int_value;
        const char *error = NULL;
        FreyaSocket sock;
        int handle;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (host == NULL || port < 1 || port > 65535) {
            free(host);
            return net_err(vm, enum_index,
                           "tcp_connect host or port is invalid");
        }
        sock = connect_to(host, (int)port, &error);
        free(host);
        if (sock == FREYA_INVALID_SOCKET) {
            return net_err(vm, enum_index, error);
        }
        handle = socket_store(sock);
        if (handle == 0) {
            close_socket(sock);
            return net_err(vm, enum_index, "too many sockets");
        }
        return freya_vm_result_value(vm, enum_index, 1,
                          freya_value_int(handle));
    }
    case FREYA_STD_TCP_LISTEN: {
        int64_t port = args[0].int_value;
        FreyaSocket sock;
        struct sockaddr_in address;
        int reuse = 1;
        int handle;
        freya_value_release(args[0]);
        if (port < 0 || port > 65535 || !net_init()) {
            return net_err(vm, enum_index,
                           "tcp_listen port is invalid");
        }
        sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock == FREYA_INVALID_SOCKET) {
            return net_err(vm, enum_index, "tcp_listen failed");
        }
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                   (const char *)&reuse, sizeof reuse);
        memset(&address, 0, sizeof address);
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons((unsigned short)port);
        if (bind(sock, (struct sockaddr *)&address,
                 sizeof address) != 0 ||
            listen(sock, 16) != 0) {
            close_socket(sock);
            return net_err(vm, enum_index, "tcp_listen failed");
        }
        handle = socket_store(sock);
        if (handle == 0) {
            close_socket(sock);
            return net_err(vm, enum_index, "too many sockets");
        }
        return freya_vm_result_value(vm, enum_index, 1,
                          freya_value_int(handle));
    }
    case FREYA_STD_TCP_ACCEPT: {
        FreyaSocket listener = socket_lookup(args[0].int_value);
        FreyaSocket sock;
        int handle;
        freya_value_release(args[0]);
        sock = listener == FREYA_INVALID_SOCKET
                   ? FREYA_INVALID_SOCKET
                   : accept(listener, NULL, NULL);
        if (sock == FREYA_INVALID_SOCKET) {
            return net_err(vm, enum_index, "tcp_accept failed");
        }
        handle = socket_store(sock);
        if (handle == 0) {
            close_socket(sock);
            return net_err(vm, enum_index, "too many sockets");
        }
        return freya_vm_result_value(vm, enum_index, 1,
                          freya_value_int(handle));
    }
    case FREYA_STD_TCP_READ: {
        FreyaSocket sock = socket_lookup(args[0].int_value);
        int64_t want = args[1].int_value;
        char *buffer;
        int got;
        FreyaValue value;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (sock == FREYA_INVALID_SOCKET || want < 0 ||
            want > 1048576) {
            return net_err(vm, enum_index, "tcp_read failed");
        }
        buffer = (char *)malloc(want == 0 ? 1 : (size_t)want);
        if (buffer == NULL) {
            return net_err(vm, enum_index, "out of memory");
        }
        got = want == 0 ? 0 : (int)recv(sock, buffer, (int)want, 0);
        if (got < 0) {
            free(buffer);
            return net_err(vm, enum_index, "tcp_read failed");
        }
        value = freya_vm_result_value(vm, enum_index, 1,
                           freya_value_string(buffer, (size_t)got));
        free(buffer);
        return value;
    }
    case FREYA_STD_TCP_WRITE: {
        FreyaSocket sock = socket_lookup(args[0].int_value);
        int sent;
        freya_value_release(args[0]);
        sent = sock == FREYA_INVALID_SOCKET
                   ? -1
                   : (int)send(sock, args[1].string->data,
                               (int)args[1].string->length, 0);
        freya_value_release(args[1]);
        if (sent < 0) {
            return net_err(vm, enum_index, "tcp_write failed");
        }
        return freya_vm_result_value(vm, enum_index, 1, freya_value_int(sent));
    }
    case FREYA_STD_TCP_CLOSE: {
        FreyaSocket sock = socket_lookup(args[0].int_value);
        if (sock != FREYA_INVALID_SOCKET) {
            close_socket(sock);
            socket_forget(args[0].int_value);
        }
        freya_value_release(args[0]);
        return freya_value_void();
    }
    case FREYA_STD_HTTP_GET:
        return http_get_value(vm, enum_index, args[0], NULL, 0);
    case FREYA_STD_HTTPS_GET:
        return http_get_value(vm, enum_index, args[0], NULL, 1);
    case FREYA_STD_HTTPS_GET_CA:
        return http_get_value(vm, enum_index, args[0], &args[1], 1);
    default:
        freya_vm_runtime_error(vm, span, "invalid std function");
        return freya_value_void();
    }
}
