#if !defined(_WIN32) && !defined(__FreeBSD__)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif

#include "build/declared_internal.h"
#include "build/remote_internal.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET FreyaRemoteNativeSocket;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <signal.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
typedef int FreyaRemoteNativeSocket;
#endif

#include "freya/cpp_support.h"

/* The remote execution wire: bounded length-prefixed
   fields over TCP, staging-path validation, and the
   path rewriting both sides share. See
   remote_internal.h for the protocol. Nothing here
   decides what runs; the client and worker do. */

static void set_reason(char *error, size_t capacity,
                       const char *message) {
    if (error == NULL || capacity == 0) return;
    snprintf(error, capacity, "%s", message);
}

/* ---- Messages ---- */

int freya_remote_message_add(FreyaRemoteMessage *message,
                             const void *data,
                             size_t length) {
    char *copy;
    if (length > FREYA_REMOTE_MAX_FIELD ||
        message->count >= FREYA_REMOTE_MAX_FIELDS ||
        message->total + length > FREYA_REMOTE_MAX_MESSAGE) {
        return 0;
    }
    if (message->count == message->capacity) {
        size_t capacity =
            message->capacity == 0 ? 16 : message->capacity * 2;
        char **fields = (char **)realloc(
            message->fields, capacity * sizeof *fields);
        size_t *lengths;
        if (fields == NULL) freya_declared_oom();
        message->fields = fields;
        lengths = (size_t *)realloc(message->lengths,
                                    capacity * sizeof *lengths);
        if (lengths == NULL) freya_declared_oom();
        message->lengths = lengths;
        message->capacity = capacity;
    }
    copy = (char *)malloc(length + 1);
    if (copy == NULL) freya_declared_oom();
    memcpy(copy, data, length);
    copy[length] = '\0';
    message->fields[message->count] = copy;
    message->lengths[message->count] = length;
    message->count++;
    message->total += length;
    return 1;
}

int freya_remote_message_add_text(FreyaRemoteMessage *message,
                                  const char *text) {
    return freya_remote_message_add(message, text,
                                    strlen(text));
}

void freya_remote_message_free(FreyaRemoteMessage *message) {
    size_t i;
    for (i = 0; i < message->count; i++) {
        free(message->fields[i]);
    }
    free(message->fields);
    free(message->lengths);
    memset(message, 0, sizeof *message);
}

const char *freya_remote_message_text(
    const FreyaRemoteMessage *message, size_t at) {
    if (at >= message->count) return NULL;
    if (memchr(message->fields[at], '\0',
               message->lengths[at]) != NULL) {
        return NULL;
    }
    return message->fields[at];
}

long freya_remote_message_count(
    const FreyaRemoteMessage *message, size_t at, long max) {
    const char *text = freya_remote_message_text(message, at);
    char *end = NULL;
    long value;
    if (text == NULL || text[0] == '\0') return -1;
    value = strtol(text, &end, 10);
    if (end == text || *end != '\0' || value < 0 ||
        value > max) {
        return -1;
    }
    return value;
}

/* ---- Sockets ---- */

int freya_remote_socket_init(void) {
#if defined(_WIN32)
    static int initialized = 0;
    WSADATA data;
    if (initialized) return 1;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 0;
    initialized = 1;
#else
    /* A peer that vanishes mid-message must fail the
       send, not kill the build or the worker. */
    signal(SIGPIPE, SIG_IGN);
#endif
    return 1;
}

void freya_remote_socket_close(FreyaRemoteSocket socket) {
    if (socket == FREYA_REMOTE_INVALID_SOCKET) return;
#if defined(_WIN32)
    closesocket((FreyaRemoteNativeSocket)socket);
#else
    close((FreyaRemoteNativeSocket)socket);
#endif
}

void freya_remote_socket_timeouts(FreyaRemoteSocket socket,
                                  int recv_ms, int send_ms) {
#if defined(_WIN32)
    DWORD recv_timeout = (DWORD)recv_ms;
    DWORD send_timeout = (DWORD)send_ms;
    setsockopt((FreyaRemoteNativeSocket)socket, SOL_SOCKET,
               SO_RCVTIMEO, (const char *)&recv_timeout,
               sizeof recv_timeout);
    setsockopt((FreyaRemoteNativeSocket)socket, SOL_SOCKET,
               SO_SNDTIMEO, (const char *)&send_timeout,
               sizeof send_timeout);
#else
    struct timeval recv_timeout;
    struct timeval send_timeout;
    recv_timeout.tv_sec = recv_ms / 1000;
    recv_timeout.tv_usec = (recv_ms % 1000) * 1000;
    send_timeout.tv_sec = send_ms / 1000;
    send_timeout.tv_usec = (send_ms % 1000) * 1000;
    setsockopt((FreyaRemoteNativeSocket)socket, SOL_SOCKET,
               SO_RCVTIMEO, &recv_timeout,
               sizeof recv_timeout);
    setsockopt((FreyaRemoteNativeSocket)socket, SOL_SOCKET,
               SO_SNDTIMEO, &send_timeout,
               sizeof send_timeout);
#endif
}

static int send_all(FreyaRemoteSocket socket_handle,
                    const void *data, size_t length) {
    const char *at = (const char *)data;
    while (length > 0) {
#if defined(_WIN32)
        int sent = send((FreyaRemoteNativeSocket)socket_handle,
                        at,
                        length > 1024u * 1024u
                            ? 1024 * 1024
                            : (int)length,
                        0);
#else
        ssize_t sent = send((FreyaRemoteNativeSocket)socket_handle,
                            at, length, 0);
#endif
        if (sent <= 0) return 0;
        at += sent;
        length -= (size_t)sent;
    }
    return 1;
}

static long long monotonic_ms(void) {
#if defined(_WIN32)
    return (long long)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 +
           (long long)(now.tv_nsec / 1000000);
#endif
}

static void set_recv_timeout_ms(FreyaRemoteSocket socket,
                                int recv_ms) {
#if defined(_WIN32)
    DWORD recv_timeout = (DWORD)recv_ms;
    setsockopt((FreyaRemoteNativeSocket)socket, SOL_SOCKET,
               SO_RCVTIMEO, (const char *)&recv_timeout,
               sizeof recv_timeout);
#else
    struct timeval recv_timeout;
    recv_timeout.tv_sec = recv_ms / 1000;
    recv_timeout.tv_usec = (recv_ms % 1000) * 1000;
    setsockopt((FreyaRemoteNativeSocket)socket, SOL_SOCKET,
               SO_RCVTIMEO, &recv_timeout,
               sizeof recv_timeout);
#endif
}

/* Receives exactly length bytes. deadline_abs_ms > 0
   is an absolute monotonic deadline for the whole
   message: before every recv the socket timeout
   shrinks to the time remaining, so bytes arriving
   one at a time cannot stretch the total. */
static int recv_exact(FreyaRemoteSocket socket_handle,
                      void *data, size_t length,
                      long long deadline_abs_ms) {
    char *at = (char *)data;
    while (length > 0) {
        if (deadline_abs_ms > 0) {
            long long remaining =
                deadline_abs_ms - monotonic_ms();
            if (remaining <= 0) return 0;
            set_recv_timeout_ms(
                socket_handle,
                remaining > 3600000 ? 3600000
                                    : (int)remaining);
        }
#if defined(_WIN32)
        int received =
            recv((FreyaRemoteNativeSocket)socket_handle, at,
                 length > 1024u * 1024u
                     ? 1024 * 1024
                     : (int)length,
                 0);
#else
        ssize_t received =
            recv((FreyaRemoteNativeSocket)socket_handle, at,
                 length, 0);
#endif
        if (received <= 0) return 0;
        at += received;
        length -= (size_t)received;
    }
    return 1;
}

FreyaRemoteSocket freya_remote_connect(const char *host,
                                       int port,
                                       int timeout_ms,
                                       char *error,
                                       size_t error_capacity) {
    struct addrinfo hints;
    struct addrinfo *results = NULL;
    struct addrinfo *at;
    char port_text[16];
    FreyaRemoteSocket connected = FREYA_REMOTE_INVALID_SOCKET;
    if (!freya_remote_socket_init()) {
        set_reason(error, error_capacity,
                   "socket support is unavailable");
        return FREYA_REMOTE_INVALID_SOCKET;
    }
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_text, sizeof port_text, "%d", port);
    if (getaddrinfo(host, port_text, &hints, &results) != 0 ||
        results == NULL) {
        set_reason(error, error_capacity,
                   "the worker host does not resolve");
        if (results != NULL) freeaddrinfo(results);
        return FREYA_REMOTE_INVALID_SOCKET;
    }
    for (at = results; at != NULL; at = at->ai_next) {
        FreyaRemoteNativeSocket handle = socket(
            at->ai_family, at->ai_socktype, at->ai_protocol);
        int ok = 0;
        if (handle ==
#if defined(_WIN32)
            INVALID_SOCKET
#else
            -1
#endif
        ) {
            continue;
        }
#if defined(_WIN32)
        {
            u_long nonblocking = 1;
            ioctlsocket(handle, FIONBIO, &nonblocking);
            if (connect(handle, at->ai_addr,
                        (int)at->ai_addrlen) == 0) {
                ok = 1;
            } else if (WSAGetLastError() ==
                       WSAEWOULDBLOCK) {
                fd_set writable;
                struct timeval wait;
                FD_ZERO(&writable);
                FD_SET(handle, &writable);
                wait.tv_sec = timeout_ms / 1000;
                wait.tv_usec = (timeout_ms % 1000) * 1000;
                if (select(0, NULL, &writable, NULL,
                           &wait) > 0) {
                    int socket_error = 0;
                    int length = sizeof socket_error;
                    ok = getsockopt(handle, SOL_SOCKET,
                                    SO_ERROR,
                                    (char *)&socket_error,
                                    &length) == 0 &&
                         socket_error == 0;
                }
            }
            nonblocking = 0;
            ioctlsocket(handle, FIONBIO, &nonblocking);
        }
#else
        {
            int flags = fcntl(handle, F_GETFL, 0);
            fcntl(handle, F_SETFL, flags | O_NONBLOCK);
            if (connect(handle, at->ai_addr,
                        at->ai_addrlen) == 0) {
                ok = 1;
            } else if (errno == EINPROGRESS) {
                fd_set writable;
                struct timeval wait;
                FD_ZERO(&writable);
                FD_SET(handle, &writable);
                wait.tv_sec = timeout_ms / 1000;
                wait.tv_usec = (timeout_ms % 1000) * 1000;
                if (select(handle + 1, NULL, &writable,
                           NULL, &wait) > 0) {
                    int socket_error = 0;
                    socklen_t length = sizeof socket_error;
                    ok = getsockopt(handle, SOL_SOCKET,
                                    SO_ERROR, &socket_error,
                                    &length) == 0 &&
                         socket_error == 0;
                }
            }
            fcntl(handle, F_SETFL, flags);
        }
#endif
        if (ok) {
            connected = (FreyaRemoteSocket)handle;
            break;
        }
        freya_remote_socket_close((FreyaRemoteSocket)handle);
    }
    freeaddrinfo(results);
    if (connected == FREYA_REMOTE_INVALID_SOCKET) {
        set_reason(error, error_capacity,
                   "the worker refused the connection or "
                   "did not answer in time");
    }
    return connected;
}

FreyaRemoteSocket freya_remote_listen(const char *host, int port,
                                      int *port_out,
                                      char *error,
                                      size_t error_capacity) {
    struct addrinfo hints;
    struct addrinfo *results = NULL;
    struct addrinfo *at;
    char port_text[16];
    FreyaRemoteSocket listener = FREYA_REMOTE_INVALID_SOCKET;
    if (!freya_remote_socket_init()) {
        set_reason(error, error_capacity,
                   "socket support is unavailable");
        return FREYA_REMOTE_INVALID_SOCKET;
    }
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICHOST;
    snprintf(port_text, sizeof port_text, "%d", port);
    if (getaddrinfo(host, port_text, &hints, &results) != 0 ||
        results == NULL) {
        /* A name the worker binds by: resolve it, then
           bind the address it names. */
        hints.ai_flags = 0;
        if (getaddrinfo(host, port_text, &hints, &results) !=
                0 ||
            results == NULL) {
            set_reason(error, error_capacity,
                       "the listen host does not resolve");
            if (results != NULL) freeaddrinfo(results);
            return FREYA_REMOTE_INVALID_SOCKET;
        }
    }
    for (at = results; at != NULL; at = at->ai_next) {
        FreyaRemoteNativeSocket handle = socket(
            at->ai_family, at->ai_socktype, at->ai_protocol);
        int reuse = 1;
        if (handle ==
#if defined(_WIN32)
            INVALID_SOCKET
#else
            -1
#endif
        ) {
            continue;
        }
        setsockopt(handle, SOL_SOCKET, SO_REUSEADDR,
                   (const char *)&reuse, sizeof reuse);
        if (bind(handle, at->ai_addr,
#if defined(_WIN32)
                 (int)at->ai_addrlen
#else
                 at->ai_addrlen
#endif
                 ) == 0 &&
            listen(handle, 16) == 0) {
            struct sockaddr_storage bound;
#if defined(_WIN32)
            int bound_length = sizeof bound;
#else
            socklen_t bound_length = sizeof bound;
#endif
            if (port_out != NULL &&
                getsockname(handle,
                            (struct sockaddr *)&bound,
                            &bound_length) == 0) {
                if (bound.ss_family == AF_INET) {
                    *port_out = ntohs(
                        ((struct sockaddr_in *)&bound)
                            ->sin_port);
                } else if (bound.ss_family == AF_INET6) {
                    *port_out = ntohs(
                        ((struct sockaddr_in6 *)&bound)
                            ->sin6_port);
                }
            }
            listener = (FreyaRemoteSocket)handle;
            break;
        }
        freya_remote_socket_close((FreyaRemoteSocket)handle);
    }
    freeaddrinfo(results);
    if (listener == FREYA_REMOTE_INVALID_SOCKET) {
        set_reason(error, error_capacity,
                   "the listen address cannot be bound");
    }
    return listener;
}

FreyaRemoteSocket freya_remote_accept(
    FreyaRemoteSocket listener) {
    FreyaRemoteNativeSocket handle =
        accept((FreyaRemoteNativeSocket)listener, NULL, NULL);
    if (handle ==
#if defined(_WIN32)
        INVALID_SOCKET
#else
        -1
#endif
    ) {
        return FREYA_REMOTE_INVALID_SOCKET;
    }
    return (FreyaRemoteSocket)handle;
}

int freya_remote_message_send(
    FreyaRemoteSocket socket_handle,
    const FreyaRemoteMessage *message) {
    size_t i;
    for (i = 0; i < message->count; i++) {
        char header[32];
        int header_length = snprintf(
            header, sizeof header, "%zu\n",
            message->lengths[i]);
        if (!send_all(socket_handle, header,
                      (size_t)header_length) ||
            !send_all(socket_handle, message->fields[i],
                      message->lengths[i])) {
            return 0;
        }
    }
    return send_all(socket_handle, "-1\n", 3);
}

int freya_remote_message_recv_bounded(
    FreyaRemoteSocket socket_handle,
    FreyaRemoteMessage *message, size_t max_field,
    size_t max_message, size_t max_fields, int deadline_ms,
    char *error, size_t error_capacity) {
    long long deadline_abs_ms =
        deadline_ms > 0 ? monotonic_ms() + deadline_ms : 0;
    memset(message, 0, sizeof *message);
    for (;;) {
        char header[24];
        size_t at = 0;
        long long length;
        char *end = NULL;
        char *data;
        for (;;) {
            char byte;
            if (!recv_exact(socket_handle, &byte, 1,
                            deadline_abs_ms)) {
                set_reason(error, error_capacity,
                           "the peer closed the "
                           "connection or timed out");
                freya_remote_message_free(message);
                return 0;
            }
            if (byte == '\n') break;
            if (at + 1 >= sizeof header) {
                set_reason(error, error_capacity,
                           "the peer sent an oversized "
                           "frame header");
                freya_remote_message_free(message);
                return 0;
            }
            header[at++] = byte;
        }
        header[at] = '\0';
        length = strtoll(header, &end, 10);
        if (end == header || *end != '\0' || length < -1) {
            set_reason(error, error_capacity,
                       "the peer sent a malformed frame "
                       "header");
            freya_remote_message_free(message);
            return 0;
        }
        if (length == -1) return 1;
        if ((unsigned long long)length > max_field) {
            set_reason(error, error_capacity,
                       "the peer sent an oversized frame");
            freya_remote_message_free(message);
            return 0;
        }
        if (message->total + (size_t)length > max_message ||
            message->count >= max_fields) {
            set_reason(error, error_capacity,
                       "the peer sent an oversized "
                       "message");
            freya_remote_message_free(message);
            return 0;
        }
        data = (char *)malloc((size_t)length + 1);
        if (data == NULL) freya_declared_oom();
        if (!recv_exact(socket_handle, data, (size_t)length,
                        deadline_abs_ms)) {
            free(data);
            set_reason(error, error_capacity,
                       "the peer closed the connection "
                       "mid-frame or timed out");
            freya_remote_message_free(message);
            return 0;
        }
        data[length] = '\0';
        if (!freya_remote_message_add(message, data,
                                      (size_t)length)) {
            free(data);
            set_reason(error, error_capacity,
                       "the peer sent an oversized "
                       "message");
            freya_remote_message_free(message);
            return 0;
        }
        free(data);
    }
}

int freya_remote_message_recv(FreyaRemoteSocket socket_handle,
                              FreyaRemoteMessage *message,
                              char *error,
                              size_t error_capacity) {
    return freya_remote_message_recv_bounded(
        socket_handle, message, FREYA_REMOTE_MAX_FIELD,
        FREYA_REMOTE_MAX_MESSAGE, FREYA_REMOTE_MAX_FIELDS, 0,
        error, error_capacity);
}

int freya_remote_host_is_loopback(const char *host) {
    size_t length;
    unsigned char address[16];
    size_t i;
    if (host == NULL || host[0] == '\0') return 0;
    length = strlen(host);
    if (length > 1 && host[length - 1] == '.') length--;
    if (length == 9) {
        const char *name = "localhost";
        int same = 1;
        for (i = 0; i < length; i++) {
            if (tolower((unsigned char)host[i]) != name[i]) {
                same = 0;
            }
        }
        if (same) return 1;
    }
    if (inet_pton(AF_INET, host, address) == 1) {
        return address[0] == 127;
    }
    if (inet_pton(AF_INET6, host, address) == 1) {
        for (i = 0; i < 15; i++) {
            if (address[i] != 0) return 0;
        }
        return address[15] == 1;
    }
    return 0;
}

int freya_remote_worker_listen_allowed(const char *host,
                                       int has_token) {
    return has_token || freya_remote_host_is_loopback(host);
}

/* ---- Staging paths and rewriting ---- */

int freya_remote_staging_path_valid(const char *path) {
    const char *at;
    size_t component = 0;
    if (path == NULL) return 0;
    if (strncmp(path, "root/", 5) != 0 &&
        strncmp(path, "out/", 4) != 0 &&
        strncmp(path, "external/", 9) != 0) {
        return 0;
    }
    for (at = path; ; at++) {
        unsigned char c = (unsigned char)*at;
        if (c == '/' || c == '\0') {
            size_t length = (size_t)(at - path) - component;
            if (length == 0) return 0;
            if (length == 1 && path[component] == '.') {
                return 0;
            }
            if (length == 2 && path[component] == '.' &&
                path[component + 1] == '.') {
                return 0;
            }
            if (c == '\0') return 1;
            component = (size_t)(at - path) + 1;
            continue;
        }
        if (c < 0x20 || c == 0x7f || c == '\\' || c == ':') {
            return 0;
        }
    }
}

static int is_separator(char c) {
    return c == '/' || c == '\\';
}

static int path_equal_ci(const char *left, const char *right,
                         size_t length) {
    size_t i;
    for (i = 0; i < length; i++) {
        char a = left[i];
        char b = right[i];
        if (is_separator(a) && is_separator(b)) continue;
#if defined(_WIN32)
        if (tolower((unsigned char)a) !=
            tolower((unsigned char)b)) {
            return 0;
        }
#else
        if (a != b) return 0;
#endif
    }
    return 1;
}

const char *freya_remote_path_below(const char *path,
                                    const char *prefix) {
    size_t length = strlen(prefix);
    while (length > 1 && is_separator(prefix[length - 1])) {
        length--;
    }
    if (strlen(path) < length ||
        !path_equal_ci(path, prefix, length)) {
        return NULL;
    }
    if (path[length] == '\0') return path + length;
    if (is_separator(path[length])) return path + length + 1;
    return NULL;
}

char *freya_remote_rewrite_token(const char *token,
                                 const char *const from[2],
                                 const char *const to[2]) {
    FreyaNativeText result;
    size_t at = 0;
    size_t length = strlen(token);
    memset(&result, 0, sizeof result);
    while (at < length) {
        int replaced = 0;
        int m;
        for (m = 0; m < 2; m++) {
            size_t prefix_length;
            if (from[m] == NULL || from[m][0] == '\0') {
                continue;
            }
            prefix_length = strlen(from[m]);
            while (prefix_length > 1 &&
                   is_separator(from[m][prefix_length - 1])) {
                prefix_length--;
            }
            if (at + prefix_length <= length &&
                path_equal_ci(token + at, from[m],
                              prefix_length) &&
                (at + prefix_length == length ||
                 is_separator(token[at + prefix_length]))) {
                freya_native_text_puts(&result, to[m]);
                at += prefix_length;
                replaced = 1;
                break;
            }
        }
        if (!replaced) {
            freya_native_text_putn(&result, token + at, 1);
            at++;
        }
    }
    if (result.data == NULL) return freya_native_copy_string("");
    return result.data;
}

char *freya_remote_hash_file(const char *path) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char hex[65];
    struct stat info;
    if (file == NULL) return NULL;
    if (stat(path, &info) != 0 ||
#if defined(_WIN32)
        (info.st_mode & _S_IFMT) != _S_IFREG
#else
        !S_ISREG(info.st_mode)
#endif
    ) {
        fclose(file);
        return NULL;
    }
    for (;;) {
        size_t read;
        if (length + 65536 > capacity) {
            capacity = capacity == 0 ? 131072 : capacity * 2;
            data = (unsigned char *)realloc(data, capacity);
            if (data == NULL) freya_declared_oom();
        }
        read = fread(data + length, 1, 65536, file);
        length += read;
        if (read < 65536) {
            if (ferror(file)) {
                fclose(file);
                free(data);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    freya_crypto_sha256_hex(data, length, hex);
    free(data);
    return freya_native_copy_string(hex);
}

/* The staging path for a declared input outside the
   root and output directory: its absolute spelling
   mirrored under external/, separators normalized and
   the drive colon dropped. NULL when the spelling has
   a component staging cannot carry. */
char *freya_remote_external_staging(const char *path) {
    FreyaNativeText result;
    const char *at = path;
    memset(&result, 0, sizeof result);
    freya_native_text_puts(&result, "external");
    if (at[0] != '\0' && at[1] == ':') at += 2;
    while (*at != '\0') {
        const char *begin;
        size_t length;
        while (is_separator(*at)) at++;
        if (*at == '\0') break;
        begin = at;
        while (*at != '\0' && !is_separator(*at)) at++;
        length = (size_t)(at - begin);
        if ((length == 1 && begin[0] == '.') ||
            (length == 2 && begin[0] == '.' &&
             begin[1] == '.')) {
            free(result.data);
            return NULL;
        }
        freya_native_text_puts(&result, "/");
        freya_native_text_putn(&result, begin, length);
    }
    if (result.data == NULL ||
        strcmp(result.data, "external") == 0 ||
        !freya_remote_staging_path_valid(result.data)) {
        free(result.data);
        return NULL;
    }
    return result.data;
}
