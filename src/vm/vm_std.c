#define _POSIX_C_SOURCE 200809L

#include "vm/internal.h"

#include "core/utf8.h"
#include "vm/platform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <dirent.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

/* Core stdlib (std.name): file IO, stdin line, argv, env,
   time, sleep, seeded random, exit. File failures are Result
   values carrying the path and the OS error text; they are never
   runtime errors. Random is xorshift64* with a fixed default seed,
   so an unseeded program is deterministic; std.random_seed
   reseeds. std.exit sets the exited flag and stops the VM through
   the failed path without a diagnostic, unwinding and releasing
   every live value.

   Newline translation is explicit, never silent. read_file and
   write_file move the exact bytes on every platform (binary
   mode). read_text_file normalizes CRLF and CR line endings to
   LF, and write_text_file writes LF line endings as CRLF, the
   Windows text convention, on every platform; an existing CRLF
   stays one CRLF and a lone CR is data. The translation is done
   here, not by the C library text mode, so it is identical on
   Linux, macOS, and Windows. */

#define FREYA_STD_FILE_LIMIT (64u * 1024u * 1024u)

static FreyaValue result_value(FreyaVm *vm, size_t enum_index, int ok,
                               FreyaValue payload) {
    return freya_value_enum(vm->program->enums[enum_index], ok ? 0 : 1,
                            payload);
}

static FreyaValue option_value(FreyaVm *vm, size_t enum_index, int some,
                               FreyaValue payload) {
    return freya_value_enum(vm->program->enums[enum_index], some ? 0 : 1,
                            payload);
}

static FreyaValue error_string(const char *path, size_t path_length,
                               const char *message) {
    size_t message_length = strlen(message);
    size_t total = path_length + 2 + message_length;
    char *buffer = (char *)malloc(total + 1);
    FreyaValue value;
    if (buffer == NULL) {
        return freya_value_string(message, message_length);
    }
    memcpy(buffer, path, path_length);
    memcpy(buffer + path_length, ": ", 2);
    memcpy(buffer + path_length + 2, message, message_length + 1);
    value = freya_value_string(buffer, total);
    free(buffer);
    return value;
}

static char *path_copy(const FreyaValue *value) {
    char *path = (char *)malloc(value->string->length + 1);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, value->string->data, value->string->length);
    path[value->string->length] = '\0';
    return path;
}


/* Normalizes CRLF and CR to LF in place; returns the new length,
   which never exceeds the old. */
static size_t normalize_newlines(char *buffer, size_t length) {
    size_t read = 0;
    size_t written = 0;
    while (read < length) {
        const char *hit =
            (const char *)memchr(buffer + read, '\r', length - read);
        size_t run = hit == NULL ? length - read
                                 : (size_t)(hit - (buffer + read));
        memmove(buffer + written, buffer + read, run);
        written += run;
        read += run;
        if (hit == NULL) {
            break;
        }
        buffer[written++] = '\n';
        read++; /* CR */
        if (read < length && buffer[read] == '\n') {
            read++; /* CRLF is one line ending */
        }
    }
    return written;
}

/* Expands LF to CRLF for write_text_file. An existing CRLF stays
   one CRLF and a lone CR is copied as data. Returns a malloc'd
   buffer, or NULL on allocation failure. */
static char *expand_newlines(const char *data, size_t length,
                             size_t *length_out) {
    size_t pos = 0;
    size_t written = 0;
    size_t capacity = length;
    char *buffer;
    if (length > SIZE_MAX / 2) {
        return NULL;
    }
    while (pos < length) {
        const char *hit =
            (const char *)memchr(data + pos, '\n', length - pos);
        if (hit == NULL) {
            break;
        }
        if (hit == data || hit[-1] != '\r') {
            capacity++;
        }
        pos = (size_t)(hit - data) + 1;
    }
    buffer = (char *)malloc(capacity == 0 ? 1 : capacity);
    if (buffer == NULL) {
        return NULL;
    }
    pos = 0;
    while (pos < length) {
        const char *hit =
            (const char *)memchr(data + pos, '\n', length - pos);
        size_t run = hit == NULL ? length - pos
                                 : (size_t)(hit - (data + pos));
        memcpy(buffer + written, data + pos, run);
        written += run;
        pos += run;
        if (hit == NULL) {
            break;
        }
        if (pos == 0 || data[pos - 1] != '\r') {
            buffer[written++] = '\r';
        }
        buffer[written++] = '\n';
        pos++; /* LF */
    }
    *length_out = written;
    return buffer;
}

static FreyaValue std_read_file(FreyaVm *vm, size_t enum_index,
                                FreyaValue path_value, int text_mode) {
    char *path = path_copy(&path_value);
    FILE *file;
    char *buffer = NULL;
    size_t length = 0;
    size_t capacity = 0;
    FreyaValue result;
    if (path == NULL) {
        result = result_value(
            vm, enum_index, 0,
            error_string(path_value.string->data,
                         path_value.string->length, "out of memory"));
        freya_value_release(path_value);
        return result;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        result = result_value(
            vm, enum_index, 0,
            error_string(path, strlen(path), strerror(errno)));
        free(path);
        freya_value_release(path_value);
        return result;
    }
    for (;;) {
        size_t want;
        size_t got;
        if (length == capacity) {
            size_t next = capacity == 0 ? 8192 : capacity * 2;
            char *grown;
            if (next > FREYA_STD_FILE_LIMIT + 1) {
                next = FREYA_STD_FILE_LIMIT + 1;
            }
            grown = (char *)realloc(buffer, next);
            if (grown == NULL) {
                fclose(file);
                free(buffer);
                result = result_value(
                    vm, enum_index, 0,
                    error_string(path, strlen(path), "out of memory"));
                free(path);
                freya_value_release(path_value);
                return result;
            }
            buffer = grown;
            capacity = next;
        }
        want = capacity - length;
        got = fread(buffer + length, 1, want, file);
        length += got;
        if (got < want) {
            if (ferror(file)) {
                int saved = errno;
                fclose(file);
                free(buffer);
                result = result_value(
                    vm, enum_index, 0,
                    error_string(path, strlen(path),
                                 saved != 0 ? strerror(saved)
                                            : "read error"));
                free(path);
                freya_value_release(path_value);
                return result;
            }
            break;
        }
        if (length > FREYA_STD_FILE_LIMIT) {
            fclose(file);
            free(buffer);
            result = result_value(
                vm, enum_index, 0,
                error_string(path, strlen(path),
                             "file is larger than the 64 MiB read "
                             "limit"));
            free(path);
            freya_value_release(path_value);
            return result;
        }
    }
    fclose(file);
    if (!freya_utf8_is_valid(buffer, length)) {
        /* Strings are always valid UTF-8; invalid file content is
           an Err, never a lossy conversion. */
        result = result_value(
            vm, enum_index, 0,
            error_string(path, strlen(path), "invalid UTF-8"));
        free(buffer);
        free(path);
        freya_value_release(path_value);
        return result;
    }
    if (text_mode) {
        length = normalize_newlines(buffer, length);
    }
    result = result_value(vm, enum_index, 1,
                          freya_value_string(buffer, length));
    free(buffer);
    free(path);
    freya_value_release(path_value);
    return result;
}

static FreyaValue std_write_file(FreyaVm *vm, size_t enum_index,
                                 FreyaValue path_value,
                                 FreyaValue content, int text_mode) {
    char *path = path_copy(&path_value);
    const char *data = content.string->data;
    size_t length = content.string->length;
    char *expanded = NULL;
    FILE *file;
    FreyaValue result;
    if (path == NULL) {
        result = result_value(
            vm, enum_index, 0,
            error_string(path_value.string->data,
                         path_value.string->length, "out of memory"));
        freya_value_release(path_value);
        freya_value_release(content);
        return result;
    }
    if (text_mode) {
        expanded = expand_newlines(data, length, &length);
        if (expanded == NULL) {
            result = result_value(
                vm, enum_index, 0,
                error_string(path, strlen(path), "out of memory"));
            free(path);
            freya_value_release(path_value);
            freya_value_release(content);
            return result;
        }
        data = expanded;
    }
    file = fopen(path, "wb");
    if (file == NULL) {
        result = result_value(
            vm, enum_index, 0,
            error_string(path, strlen(path), strerror(errno)));
        free(expanded);
        free(path);
        freya_value_release(path_value);
        freya_value_release(content);
        return result;
    }
    if (length > 0 && fwrite(data, 1, length, file) != length) {
        int saved = errno;
        fclose(file);
        result = result_value(
            vm, enum_index, 0,
            error_string(path, strlen(path),
                         saved != 0 ? strerror(saved) : "write error"));
        free(expanded);
        free(path);
        freya_value_release(path_value);
        freya_value_release(content);
        return result;
    }
    if (fclose(file) != 0) {
        result = result_value(
            vm, enum_index, 0,
            error_string(path, strlen(path), strerror(errno)));
        free(expanded);
        free(path);
        freya_value_release(path_value);
        freya_value_release(content);
        return result;
    }
    /* Ok is the byte count on disk, after any translation. */
    result = result_value(vm, enum_index, 1,
                          freya_value_int((int64_t)length));
    free(expanded);
    free(path);
    freya_value_release(path_value);
    freya_value_release(content);
    return result;
}

static FreyaValue std_read_line(FreyaVm *vm, size_t enum_index,
                                FreyaSpan span) {
    size_t capacity = 128;
    size_t length = 0;
    char *buffer = (char *)malloc(capacity);
    /* The REPL supplies its session input stream instead of
       stdin, so read_line consumes the next session line. */
    FILE *input = vm->options.input != NULL ? vm->options.input
                                            : stdin;
    int c;
    FreyaValue result;
    if (buffer == NULL) {
        return option_value(vm, enum_index, 0, freya_value_void());
    }
    /* LF, CRLF, and CR all terminate the line, as in source text.
       The CLI puts stdin in binary mode on Windows, so no C
       library translation hides the raw terminators. */
    while ((c = fgetc(input)) != EOF) {
        if (c == '\n') {
            break;
        }
        if (c == '\r') {
            int next = fgetc(input);
            if (next != '\n' && next != EOF) {
                ungetc(next, input);
            }
            break;
        }
        if (length + 1 >= capacity) {
            char *grown;
            capacity *= 2;
            grown = (char *)realloc(buffer, capacity);
            if (grown == NULL) {
                free(buffer);
                return option_value(vm, enum_index, 0,
                                    freya_value_void());
            }
            buffer = grown;
        }
        buffer[length++] = (char)c;
    }
    if (c == EOF && length == 0) {
        free(buffer);
        return option_value(vm, enum_index, 0, freya_value_void());
    }
    if (!freya_utf8_is_valid(buffer, length)) {
        freya_vm_runtime_error(vm, span,
                               "std.read_line input is not valid "
                               "UTF-8");
        free(buffer);
        return option_value(vm, enum_index, 0, freya_value_void());
    }
    result = option_value(vm, enum_index, 1,
                          freya_value_string(buffer, length));
    free(buffer);
    return result;
}

static uint64_t random_next(FreyaVm *vm) {
    uint64_t x = vm->rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    vm->rng_state = x;
    return x * UINT64_C(2685821657736338717);
}


/* SHA-256 (FIPS 180-4) and HMAC, plus filesystem, process,
   and TCP primitives. Sockets are small integer handles into
   a process table; closing twice is a no-op. */
static const uint32_t SHA256_K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
    0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
    0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
    0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
    0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define SHA256_ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256(const unsigned char *data, size_t length,
                   unsigned char out[32]) {
    uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372,
                         0xa54ff53a, 0x510e527f, 0x9b05688c,
                         0x1f83d9ab, 0x5be0cd19};
    size_t padded = ((length + 9 + 63) / 64) * 64;
    unsigned char *buffer =
        (unsigned char *)calloc(padded, 1);
    size_t block;
    int i;
    if (buffer == NULL) {
        memset(out, 0, 32);
        return;
    }
    memcpy(buffer, data, length);
    buffer[length] = 0x80;
    {
        uint64_t bits = (uint64_t)length * 8;
        for (i = 0; i < 8; i++) {
            buffer[padded - 1 - i] =
                (unsigned char)(bits >> (i * 8));
        }
    }
    for (block = 0; block < padded; block += 64) {
        uint32_t w[64];
        uint32_t a, b, c, d, e, f, g, h;
        for (i = 0; i < 16; i++) {
            w[i] = ((uint32_t)buffer[block + i * 4] << 24) |
                   ((uint32_t)buffer[block + i * 4 + 1] << 16) |
                   ((uint32_t)buffer[block + i * 4 + 2] << 8) |
                   (uint32_t)buffer[block + i * 4 + 3];
        }
        for (i = 16; i < 64; i++) {
            uint32_t s0 = SHA256_ROTR(w[i - 15], 7) ^
                          SHA256_ROTR(w[i - 15], 18) ^
                          (w[i - 15] >> 3);
            uint32_t s1 = SHA256_ROTR(w[i - 2], 17) ^
                          SHA256_ROTR(w[i - 2], 19) ^
                          (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        a = state[0]; b = state[1]; c = state[2]; d = state[3];
        e = state[4]; f = state[5]; g = state[6]; h = state[7];
        for (i = 0; i < 64; i++) {
            uint32_t s1 = SHA256_ROTR(e, 6) ^ SHA256_ROTR(e, 11) ^
                          SHA256_ROTR(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t temp1 =
                h + s1 + ch + SHA256_K[i] + w[i];
            uint32_t s0 = SHA256_ROTR(a, 2) ^ SHA256_ROTR(a, 13) ^
                          SHA256_ROTR(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = s0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c;
        state[3] += d; state[4] += e; state[5] += f;
        state[6] += g; state[7] += h;
    }
    free(buffer);
    for (i = 0; i < 8; i++) {
        out[i * 4] = (unsigned char)(state[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(state[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(state[i] >> 8);
        out[i * 4 + 3] = (unsigned char)state[i];
    }
}

static FreyaValue hex_value(const unsigned char *bytes,
                            size_t length) {
    static const char digits[] = "0123456789abcdef";
    char *text = (char *)malloc(length * 2 + 1);
    FreyaValue value;
    size_t i;
    if (text == NULL) {
        return freya_value_string("", 0);
    }
    for (i = 0; i < length; i++) {
        text[i * 2] = digits[bytes[i] >> 4];
        text[i * 2 + 1] = digits[bytes[i] & 15];
    }
    text[length * 2] = '\0';
    value = freya_value_string(text, length * 2);
    free(text);
    return value;
}

#if defined(_WIN32)
typedef SOCKET FreyaSocket;
#define FREYA_INVALID_SOCKET INVALID_SOCKET
#else
typedef int FreyaSocket;
#define FREYA_INVALID_SOCKET (-1)
#endif

static FreyaSocket socket_table[64];
static int socket_table_ready;

static int socket_store(FreyaSocket sock) {
    size_t i;
    if (!socket_table_ready) {
        for (i = 0; i < 64; i++) {
            socket_table[i] = FREYA_INVALID_SOCKET;
        }
        socket_table_ready = 1;
    }
    for (i = 0; i < 64; i++) {
        if (socket_table[i] == FREYA_INVALID_SOCKET) {
            socket_table[i] = sock;
            return (int)i + 1;
        }
    }
    return 0;
}

static FreyaSocket socket_lookup(int64_t handle) {
    if (handle < 1 || handle > 64 || !socket_table_ready) {
        return FREYA_INVALID_SOCKET;
    }
    return socket_table[handle - 1];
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
#endif
    return 1;
}

static FreyaValue net_error(FreyaVm *vm, size_t enum_index,
                            const char *message) {
    return result_value(vm, enum_index, 0,
                        freya_value_string(message,
                                           strlen(message)));
}

static FreyaValue std_tcp_connect(FreyaVm *vm, size_t enum_index,
                                  FreyaValue host_value,
                                  int64_t port) {
    char *host = path_copy(&host_value);
    char port_text[16];
    struct addrinfo hints;
    struct addrinfo *addresses = NULL;
    struct addrinfo *at;
    FreyaSocket sock = FREYA_INVALID_SOCKET;
    int handle;
    freya_value_release(host_value);
    if (host == NULL || !net_init()) {
        free(host);
        return net_error(vm, enum_index, "tcp_connect failed");
    }
    snprintf(port_text, sizeof port_text, "%lld",
             (long long)port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port_text, &hints, &addresses) != 0) {
        free(host);
        return net_error(vm, enum_index, "cannot resolve host");
    }
    free(host);
    for (at = addresses; at != NULL; at = at->ai_next) {
        sock = socket(at->ai_family, at->ai_socktype,
                      at->ai_protocol);
        if (sock == FREYA_INVALID_SOCKET) {
            continue;
        }
        if (connect(sock, at->ai_addr,
                    (int)at->ai_addrlen) == 0) {
            break;
        }
#if defined(_WIN32)
        closesocket(sock);
#else
        close(sock);
#endif
        sock = FREYA_INVALID_SOCKET;
    }
    freeaddrinfo(addresses);
    if (sock == FREYA_INVALID_SOCKET) {
        return net_error(vm, enum_index, "connect failed");
    }
    handle = socket_store(sock);
    if (handle == 0) {
        return net_error(vm, enum_index, "too many sockets");
    }
    return result_value(vm, enum_index, 1, freya_value_int(handle));
}

static FreyaValue std_http_get(FreyaVm *vm, size_t enum_index,
                               FreyaValue url_value) {
    char *url = path_copy(&url_value);
    char host[512];
    char path[1024];
    int port = 80;
    const char *cursor;
    FreyaValue connected;
    int64_t handle;
    FreyaSocket sock;
    char request[2048];
    char *response = NULL;
    size_t length = 0;
    size_t capacity = 0;
    freya_value_release(url_value);
    if (url == NULL || strncmp(url, "http://", 7) != 0) {
        free(url);
        return net_error(vm, enum_index,
                         "http_get supports http:// URLs; use a "
                         "TLS library through the FFI for https");
    }
    cursor = url + 7;
    {
        const char *slash = strchr(cursor, '/');
        const char *colon = strchr(cursor, ':');
        size_t host_length;
        if (slash == NULL) {
            snprintf(path, sizeof path, "/");
            host_length = strlen(cursor);
        } else {
            snprintf(path, sizeof path, "%s", slash);
            host_length = (size_t)(slash - cursor);
        }
        if (colon != NULL && colon < cursor + host_length) {
            port = atoi(colon + 1);
            host_length = (size_t)(colon - cursor);
        }
        if (host_length >= sizeof host) {
            host_length = sizeof host - 1;
        }
        memcpy(host, cursor, host_length);
        host[host_length] = '\0';
    }
    free(url);
    connected = std_tcp_connect(
        vm, enum_index, freya_value_string(host, strlen(host)),
        port);
    if (connected.enum_variant != 0) {
        return connected;
    }
    handle = connected.enum_payload->int_value;
    freya_value_release(connected);
    sock = socket_lookup(handle);
    snprintf(request, sizeof request,
             "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: "
             "close\r\n\r\n",
             path, host);
    if (send(sock, request, (int)strlen(request), 0) < 0) {
        return net_error(vm, enum_index, "http send failed");
    }
    for (;;) {
        char chunk[4096];
        int got = (int)recv(sock, chunk, sizeof chunk, 0);
        if (got < 0) {
            free(response);
            return net_error(vm, enum_index, "http read failed");
        }
        if (got == 0) {
            break;
        }
        if (length + (size_t)got + 1 > capacity) {
            capacity = (length + (size_t)got + 1) * 2;
            response = (char *)realloc(response, capacity);
            if (response == NULL) {
                return net_error(vm, enum_index, "out of memory");
            }
        }
        memcpy(response + length, chunk, (size_t)got);
        length += (size_t)got;
    }
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
    socket_table[handle - 1] = FREYA_INVALID_SOCKET;
    {
        const char *body = response == NULL
                               ? ""
                               : strstr(response, "\r\n\r\n");
        FreyaValue value;
        if (body != NULL) {
            body += 4;
            value = result_value(
                vm, enum_index, 1,
                freya_value_string(
                    body, length - (size_t)(body - response)));
        } else {
            value = result_value(
                vm, enum_index, 1,
                freya_value_string(response == NULL ? "" : response,
                                   length));
        }
        free(response);
        return value;
    }
}

void freya_vm_call_std(FreyaVm *vm, FreyaStdFn id, size_t argc,
                       size_t enum_index, FreyaSpan span) {
    FreyaValue args[3];
    size_t i;
    for (i = argc; i > 0; i--) {
        args[i - 1] = freya_vm_pop(vm);
    }
    switch (id) {
    case FREYA_STD_REFLECT_TYPE_NAMES:
    case FREYA_STD_REFLECT_TYPE_INFO:
    case FREYA_STD_REFLECT_TYPE_NAME:
    case FREYA_STD_REFLECT_GET_FIELD:
    case FREYA_STD_REFLECT_CALL_DYN:
    case FREYA_STD_REFLECT_TO_JSON:
    case FREYA_STD_REFLECT_FROM_JSON:
        freya_vm_push(vm, freya_vm_reflect_call(vm, id, args, argc,
                                               enum_index, span));
        break;
    case FREYA_STD_READ_FILE:
    case FREYA_STD_READ_TEXT_FILE:
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std file reading")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, std_read_file(vm, enum_index, args[0],
                                            id == FREYA_STD_READ_TEXT_FILE));
        }
        break;
    case FREYA_STD_WRITE_FILE:
    case FREYA_STD_WRITE_TEXT_FILE:
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std file writing")) {
            freya_value_release(args[0]);
            freya_value_release(args[1]);
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, std_write_file(
                                  vm, enum_index, args[0], args[1],
                                  id == FREYA_STD_WRITE_TEXT_FILE));
        }
        break;
    case FREYA_STD_READ_LINE:
        if (!freya_vm_has_capability(vm, FREYA_CAP_STDIN, span,
                                     "std.read_line")) {
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, std_read_line(vm, enum_index, span));
        }
        break;
    case FREYA_STD_ARGS: {
        FreyaValue array;
        if (!freya_vm_has_capability(vm, FREYA_CAP_ENV, span,
                                     "std.args")) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        array =
            freya_value_array(vm->options.program_arg_count);
        for (i = 0; i < vm->options.program_arg_count; i++) {
            const char *arg = vm->options.program_args[i];
            if (!freya_utf8_is_valid(arg, strlen(arg))) {
                freya_vm_runtime_error(
                    vm, span,
                    "program argument is not valid UTF-8");
                array.array->items[i] = freya_value_string("", 0);
            } else {
                array.array->items[i] =
                    freya_value_string(arg, strlen(arg));
            }
        }
        freya_vm_push(vm, array);
        break;
    }
    case FREYA_STD_ENV: {
        char *name;
        if (!freya_vm_has_capability(vm, FREYA_CAP_ENV, span,
                                     "std.env")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        name = path_copy(&args[0]);
        const char *value = name == NULL ? NULL : getenv(name);
        if (value == NULL) {
            freya_vm_push(vm, option_value(vm, enum_index, 0,
                                           freya_value_void()));
        } else if (!freya_utf8_is_valid(value, strlen(value))) {
            freya_vm_runtime_error(
                vm, span,
                "environment value is not valid UTF-8");
            freya_vm_push(vm, option_value(vm, enum_index, 0,
                                           freya_value_void()));
        } else {
            freya_vm_push(
                vm, option_value(vm, enum_index, 1,
                                 freya_value_string(value,
                                                    strlen(value))));
        }
        free(name);
        freya_value_release(args[0]);
        break;
    }
    case FREYA_STD_TIME_NOW: {
#if defined(_WIN32)
        /* FILETIME counts 100 ns intervals since 1601; the Unix
           epoch offset is 11644473600 seconds. */
        FILETIME file_time;
        ULARGE_INTEGER ticks;
        GetSystemTimeAsFileTime(&file_time);
        ticks.LowPart = file_time.dwLowDateTime;
        ticks.HighPart = file_time.dwHighDateTime;
        freya_vm_push(vm, freya_value_float(
                              (double)ticks.QuadPart / 1e7 -
                              11644473600.0));
#else
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        freya_vm_push(
            vm, freya_value_float((double)now.tv_sec +
                                  (double)now.tv_nsec / 1e9));
#endif
        break;
    }
    case FREYA_STD_SLEEP_MS: {
        int64_t ms = args[0].int_value;
        freya_value_release(args[0]);
        if (ms < 0) {
            freya_vm_runtime_error(vm, span,
                                   "std.sleep_ms duration is negative");
            freya_vm_push(vm, freya_value_void());
            break;
        }
#if defined(_WIN32)
        while (ms > 0) {
            DWORD sleep_chunk = ms > 3600000 ? 3600000 : (DWORD)ms;
            Sleep(sleep_chunk);
            ms -= sleep_chunk;
        }
#else
        {
            struct timespec request;
            request.tv_sec = (time_t)(ms / 1000);
            request.tv_nsec = (long)(ms % 1000) * 1000000L;
            while (nanosleep(&request, &request) != 0 &&
                   errno == EINTR) {
                /* Resume after a signal so the sleep lasts at
                   least the requested duration. */
            }
        }
#endif
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_STD_RANDOM_SEED:
        /* Seed 0 maps to the default state: xorshift state must be
           nonzero. */
        vm->rng_state = args[0].int_value == 0
                            ? UINT64_C(0x9E3779B97F4A7C15)
                            : (uint64_t)args[0].int_value;
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_STD_RANDOM_INT: {
        int64_t min = args[0].int_value;
        int64_t max = args[1].int_value;
        uint64_t range;
        uint64_t draw;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (min > max) {
            freya_vm_runtime_error(
                vm, span, "std.random_int minimum exceeds maximum");
            freya_vm_push(vm, freya_value_int(0));
            break;
        }
        range = (uint64_t)max - (uint64_t)min + 1;
        if (range == 0) {
            /* Full int64 range. */
            draw = random_next(vm);
            freya_vm_push(vm, freya_value_int((int64_t)draw));
            break;
        }
        /* Rejection sampling: no modulo bias. */
        {
            uint64_t limit = UINT64_MAX - (UINT64_MAX % range);
            do {
                draw = random_next(vm);
            } while (draw >= limit);
        }
        freya_vm_push(
            vm, freya_value_int((int64_t)((uint64_t)min + draw % range)));
        break;
    }
    case FREYA_STD_STRING_FROM_BYTES: {
        FreyaValue bytes = args[0];
        size_t length = bytes.array->length;
        char *buffer = (char *)malloc(length == 0 ? 1 : length);
        int ok = buffer != NULL;
        for (i = 0; ok && i < length; i++) {
            int64_t byte = bytes.array->items[i].int_value;
            if (byte < 0 || byte > 255) {
                ok = 0;
            } else {
                buffer[i] = (char)byte;
            }
        }
        if (ok && !freya_utf8_is_valid(buffer, length)) ok = 0;
        if (!ok) {
            freya_vm_push(
                vm, result_value(vm, enum_index, 0,
                                 freya_value_string("invalid UTF-8", 13)));
        } else {
            freya_vm_push(vm, result_value(
                                  vm, enum_index, 1,
                                  freya_value_string(buffer, length)));
        }
        free(buffer);
        freya_value_release(bytes);
        break;
    }
    case FREYA_STD_JSON_PARSE:
        freya_vm_push(vm, freya_vm_json_parse(vm, enum_index, args[0]));
        break;
    case FREYA_STD_JSON_STRINGIFY:
        freya_vm_push(vm,
                      freya_vm_json_stringify(vm, args[0], span));
        break;
    case FREYA_STD_EXIT:
        if (!freya_vm_has_capability(vm, FREYA_CAP_EXIT, span,
                                     "std.exit")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        vm->exited = 1;
        vm->exit_code = (int)args[0].int_value;
        /* Stop through the failed path so every caller, adapter,
           and JIT helper unwinds; no diagnostic is recorded. */
        vm->failed = 1;
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_STD_ASYNC_SLEEP: {
        int64_t ms = args[0].int_value;
        freya_value_release(args[0]);
        if (ms < 0) {
            freya_vm_runtime_error(
                vm, span, "std.async_sleep duration is negative");
            freya_vm_push(vm, freya_value_void());
            break;
        }
        freya_vm_push(vm, freya_vm_future_primitive(
                              vm, 1,
                              freya_value_int(freya_now_ms() + ms),
                              enum_index));
        break;
    }
    case FREYA_STD_ASYNC_YIELD:
        freya_vm_push(vm, freya_vm_future_primitive(
                              vm, 2, freya_value_void(), enum_index));
        break;
    case FREYA_STD_SPAWN:
        freya_vm_push(vm, freya_vm_spawn(vm, args[0], span));
        break;
    case FREYA_STD_BLOCK_ON:
        freya_vm_push(vm, freya_vm_block_on(vm, args[0], span));
        break;
    case FREYA_STD_CHANNEL:
        freya_vm_push(vm, freya_vm_channel_new(
                              vm, args[0].int_value, span));
        freya_value_release(args[0]);
        break;
    case FREYA_STD_THREAD_SPAWN: {
        FreyaValue handle = freya_vm_thread_spawn(vm, args[0], span);
        freya_value_release(args[0]);
        freya_vm_push(vm, handle);
        break;
    }
    case FREYA_STD_ASYNC_RECV:
        freya_vm_push(vm, freya_vm_future_primitive(vm, 3, args[0],
                                                    enum_index));
        break;
    case FREYA_STD_ASYNC_READ_FILE:
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std.async_read_file")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        freya_vm_push(vm, freya_vm_future_primitive(vm, 4, args[0],
                                                    enum_index));
        break;
    case FREYA_STD_ASYNC_SEND: {
        /* Aux is [channel, value], retained until the send
           lands or the channel closes. */
        FreyaValue aux = freya_value_array(2);
        aux.array->items[0] = args[0];
        aux.array->items[1] = args[1];
        freya_vm_push(vm, freya_vm_future_primitive(vm, 5, aux,
                                                    enum_index));
        break;
    }
    case FREYA_STD_ASYNC_WRITE_FILE: {
        FreyaValue aux;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std.async_write_file")) {
            freya_value_release(args[0]);
            freya_value_release(args[1]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        aux = freya_value_array(2);
        aux.array->items[0] = args[0];
        aux.array->items[1] = args[1];
        freya_vm_push(vm, freya_vm_future_primitive(vm, 6, aux,
                                                    enum_index));
        break;
    }
    case FREYA_STD_FFI_NULL:
    case FREYA_STD_FFI_ALLOC:
    case FREYA_STD_FFI_FREE:
    case FREYA_STD_FFI_PTR_ADD:
    case FREYA_STD_FFI_READ_INT:
    case FREYA_STD_FFI_WRITE_INT:
    case FREYA_STD_FFI_READ_FLOAT:
    case FREYA_STD_FFI_WRITE_FLOAT:
    case FREYA_STD_FFI_READ_BYTE:
    case FREYA_STD_FFI_WRITE_BYTE:
    case FREYA_STD_FFI_IS_NULL:
    case FREYA_STD_FFI_CALLBACK: {
        FreyaValue result =
            freya_vm_ffi_primitive(vm, id, enum_index, args, span);
        size_t a;
        for (a = 0; a < argc; a++) {
            freya_value_release(args[a]);
        }
        freya_vm_push(vm, result);
        break;
    }

    case FREYA_STD_FS_EXISTS: {
        char *path;
        struct stat info;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std.fs_exists")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
        freya_vm_push(vm, freya_value_bool(
                              path != NULL &&
                              stat(path, &info) == 0));
        free(path);
        freya_value_release(args[0]);
        break;
    }
    case FREYA_STD_FS_REMOVE:
    case FREYA_STD_FS_MKDIR: {
        char *path;
        int ok;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std filesystem")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
        if (id == FREYA_STD_FS_REMOVE) {
            ok = path != NULL &&
                 (remove(path) == 0 ||
#if defined(_WIN32)
                  _rmdir(path) == 0
#else
                  rmdir(path) == 0
#endif
                 );
        } else {
#if defined(_WIN32)
            ok = path != NULL && _mkdir(path) == 0;
#else
            ok = path != NULL && mkdir(path, 0777) == 0;
#endif
        }
        freya_vm_push(
            vm, ok ? result_value(vm, enum_index, 1,
                                  freya_value_int(0))
                   : net_error(vm, enum_index,
                               "filesystem operation failed"));
        free(path);
        freya_value_release(args[0]);
        break;
    }
    case FREYA_STD_FS_READ_DIR: {
        char *path;
        FreyaValue array = freya_value_array(0);
        size_t count = 0;
        size_t capacity = 0;
        int ok = 0;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std.fs_read_dir")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
#if defined(_WIN32)
        {
            char pattern[2048];
            WIN32_FIND_DATAA found;
            HANDLE handle;
            snprintf(pattern, sizeof pattern, "%s/*",
                     path == NULL ? "" : path);
            handle = FindFirstFileA(pattern, &found);
            if (handle != INVALID_HANDLE_VALUE) {
                ok = 1;
                do {
                    if (found.cFileName[0] == '.') continue;
                    if (count == capacity) {
                        FreyaValue grown = freya_value_array(
                            capacity == 0 ? 8 : capacity * 2);
                        memcpy(grown.array->items,
                               array.array->items,
                               count * sizeof *grown.array->items);
                        memset(array.array->items, 0,
                               count * sizeof *array.array->items);
                        freya_value_release(array);
                        array = grown;
                        capacity = grown.array->length;
                    }
                    array.array->items[count++] = freya_value_string(
                        found.cFileName,
                        strlen(found.cFileName));
                } while (FindNextFileA(handle, &found));
                FindClose(handle);
            }
        }
#else
        {
            DIR *dir = path == NULL ? NULL : opendir(path);
            if (dir != NULL) {
                struct dirent *entry;
                ok = 1;
                while ((entry = readdir(dir)) != NULL) {
                    if (entry->d_name[0] == '.') continue;
                    if (count == capacity) {
                        FreyaValue grown = freya_value_array(
                            capacity == 0 ? 8 : capacity * 2);
                        memcpy(grown.array->items,
                               array.array->items,
                               count * sizeof *grown.array->items);
                        memset(array.array->items, 0,
                               count * sizeof *array.array->items);
                        freya_value_release(array);
                        array = grown;
                        capacity = grown.array->length;
                    }
                    array.array->items[count++] = freya_value_string(
                        entry->d_name, strlen(entry->d_name));
                }
                closedir(dir);
            }
        }
#endif
        array.array->length = count;
        freya_vm_push(vm, ok ? result_value(vm, enum_index, 1, array)
                             : (freya_value_release(array),
                                net_error(vm, enum_index,
                                          "cannot read directory")));
        free(path);
        freya_value_release(args[0]);
        break;
    }
    case FREYA_STD_ENV_SET: {
        char *name;
        char *value;
        if (!freya_vm_has_capability(vm, FREYA_CAP_ENV, span,
                                     "std.env_set")) {
            freya_value_release(args[0]);
            freya_value_release(args[1]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        name = path_copy(&args[0]);
        value = path_copy(&args[1]);
        if (name != NULL && value != NULL) {
#if defined(_WIN32)
            _putenv_s(name, value);
#else
            setenv(name, value, 1);
#endif
        }
        free(name);
        free(value);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_STD_PROCESS_RUN: {
        char *command;
        int status;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std.process_run")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        command = path_copy(&args[0]);
        status = command == NULL ? -1 : system(command);
        free(command);
        freya_value_release(args[0]);
        freya_vm_push(vm, result_value(vm, enum_index, 1,
                                       freya_value_int(status)));
        break;
    }
    case FREYA_STD_CRYPTO_SHA256: {
        unsigned char digest[32];
        sha256((const unsigned char *)args[0].string->data,
               args[0].string->length, digest);
        freya_value_release(args[0]);
        freya_vm_push(vm, hex_value(digest, 32));
        break;
    }
    case FREYA_STD_CRYPTO_HMAC_SHA256: {
        unsigned char key_block[64];
        unsigned char inner_pad[64];
        unsigned char outer_pad[64];
        unsigned char inner_digest[32];
        unsigned char digest[32];
        unsigned char *inner;
        unsigned char *outer;
        size_t k;
        memset(key_block, 0, sizeof key_block);
        if (args[0].string->length > 64) {
            sha256((const unsigned char *)args[0].string->data,
                   args[0].string->length, key_block);
        } else {
            memcpy(key_block, args[0].string->data,
                   args[0].string->length);
        }
        for (k = 0; k < 64; k++) {
            inner_pad[k] = (unsigned char)(key_block[k] ^ 0x36);
            outer_pad[k] = (unsigned char)(key_block[k] ^ 0x5c);
        }
        inner = (unsigned char *)malloc(64 + args[1].string->length);
        memcpy(inner, inner_pad, 64);
        memcpy(inner + 64, args[1].string->data,
               args[1].string->length);
        sha256(inner, 64 + args[1].string->length, inner_digest);
        free(inner);
        outer = (unsigned char *)malloc(64 + 32);
        memcpy(outer, outer_pad, 64);
        memcpy(outer + 64, inner_digest, 32);
        sha256(outer, 64 + 32, digest);
        free(outer);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_vm_push(vm, hex_value(digest, 32));
        break;
    }
    case FREYA_STD_RANDOM_BYTES: {
        int64_t count = args[0].int_value;
        unsigned char *bytes;
        size_t k;
        if (count < 0 || count > 1048576) {
            freya_vm_runtime_error(
                vm, span,
                "std.random_bytes count must be between 0 and "
                "1048576");
            freya_vm_push(vm, freya_value_string("", 0));
            break;
        }
        bytes = (unsigned char *)malloc(count == 0 ? 1 : (size_t)count);
        {
            FILE *source = fopen("/dev/urandom", "rb");
            if (source != NULL) {
                size_t got = fread(bytes, 1, (size_t)count, source);
                fclose(source);
                if (got != (size_t)count) {
                    source = NULL;
                }
            }
            if (source == NULL) {
                for (k = 0; i < (size_t)count; i++) {
                    bytes[k] = (unsigned char)random_next(vm);
                }
            }
        }
        freya_vm_push(vm, hex_value(bytes, (size_t)count));
        free(bytes);
        break;
    }
    case FREYA_STD_TCP_CONNECT:
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std.tcp_connect")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        freya_vm_push(vm, std_tcp_connect(vm, enum_index, args[0],
                                          args[1].int_value));
        break;
    case FREYA_STD_TCP_LISTEN: {
        FreyaSocket sock;
        struct sockaddr_in address;
        int handle;
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std.tcp_listen") ||
            !net_init()) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        sock = socket(AF_INET, SOCK_STREAM, 0);
        memset(&address, 0, sizeof address);
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port =
            htons((unsigned short)args[0].int_value);
        {
            int reuse = 1;
            setsockopt(sock, SOL_SOCKET, SO_REUSEADDR,
                       (const char *)&reuse, sizeof reuse);
        }
        if (sock == FREYA_INVALID_SOCKET ||
            bind(sock, (struct sockaddr *)&address,
                 sizeof address) != 0 ||
            listen(sock, 16) != 0) {
            freya_vm_push(vm, net_error(vm, enum_index,
                                        "tcp_listen failed"));
            break;
        }
        handle = socket_store(sock);
        freya_vm_push(vm, handle == 0
                              ? net_error(vm, enum_index,
                                          "too many sockets")
                              : result_value(
                                    vm, enum_index, 1,
                                    freya_value_int(handle)));
        break;
    }
    case FREYA_STD_TCP_ACCEPT: {
        FreyaSocket listener = socket_lookup(args[0].int_value);
        FreyaSocket sock;
        int handle;
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std.tcp_accept")) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        sock = listener == FREYA_INVALID_SOCKET
                   ? FREYA_INVALID_SOCKET
                   : accept(listener, NULL, NULL);
        if (sock == FREYA_INVALID_SOCKET) {
            freya_vm_push(vm, net_error(vm, enum_index,
                                        "tcp_accept failed"));
            break;
        }
        handle = socket_store(sock);
        freya_vm_push(vm, handle == 0
                              ? net_error(vm, enum_index,
                                          "too many sockets")
                              : result_value(
                                    vm, enum_index, 1,
                                    freya_value_int(handle)));
        break;
    }
    case FREYA_STD_TCP_READ: {
        FreyaSocket sock = socket_lookup(args[0].int_value);
        int64_t want = args[1].int_value;
        char *buffer;
        int got;
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std.tcp_read")) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        if (sock == FREYA_INVALID_SOCKET || want < 0 ||
            want > 1048576) {
            freya_vm_push(vm, net_error(vm, enum_index,
                                        "tcp_read failed"));
            break;
        }
        buffer = (char *)malloc(want == 0 ? 1 : (size_t)want);
        got = (int)recv(sock, buffer, (int)want, 0);
        if (got < 0) {
            free(buffer);
            freya_vm_push(vm, net_error(vm, enum_index,
                                        "tcp_read failed"));
            break;
        }
        freya_vm_push(vm, result_value(
                              vm, enum_index, 1,
                              freya_value_string(buffer,
                                                 (size_t)got)));
        free(buffer);
        break;
    }
    case FREYA_STD_TCP_WRITE: {
        FreyaSocket sock = socket_lookup(args[0].int_value);
        int sent;
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std.tcp_write")) {
            freya_value_release(args[1]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        sent = sock == FREYA_INVALID_SOCKET
                   ? -1
                   : (int)send(sock, args[1].string->data,
                               (int)args[1].string->length, 0);
        freya_value_release(args[1]);
        freya_vm_push(vm, sent < 0
                              ? net_error(vm, enum_index,
                                          "tcp_write failed")
                              : result_value(vm, enum_index, 1,
                                             freya_value_int(sent)));
        break;
    }
    case FREYA_STD_TCP_CLOSE: {
        FreyaSocket sock = socket_lookup(args[0].int_value);
        if (sock != FREYA_INVALID_SOCKET) {
#if defined(_WIN32)
            closesocket(sock);
#else
            close(sock);
#endif
            socket_table[args[0].int_value - 1] =
                FREYA_INVALID_SOCKET;
        }
        freya_vm_push(vm, freya_value_void());
        break;
    }
    case FREYA_STD_HTTP_GET:
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std.http_get")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        freya_vm_push(vm, std_http_get(vm, enum_index, args[0]));
        break;

    case FREYA_STD_STRING_REVERSE: {
        /* Codepoint reverse in one pass over the bytes. */
        const char *data = args[0].string->data;
        size_t length = args[0].string->length;
        char *out = (char *)malloc(length + 1);
        size_t read_at = length;
        size_t write_at = 0;
        if (out == NULL) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_string("", 0));
            break;
        }
        while (read_at > 0) {
            size_t start = read_at - 1;
            while (start > 0 &&
                   (data[start] & 0xC0) == 0x80) {
                start--;
            }
            memcpy(out + write_at, data + start, read_at - start);
            write_at += read_at - start;
            read_at = start;
        }
        out[length] = '\0';
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_value_string(out, length));
        free(out);
        break;
    }
    case FREYA_STD_STRING_COUNT: {
        /* Non-overlapping occurrences; empty needle counts 0. */
        const char *text = args[0].string->data;
        size_t text_length = args[0].string->length;
        const char *needle = args[1].string->data;
        size_t needle_length = args[1].string->length;
        int64_t count = 0;
        size_t at = 0;
        if (needle_length > 0) {
            while (at + needle_length <= text_length) {
                if (memcmp(text + at, needle, needle_length) ==
                    0) {
                    count++;
                    at += needle_length;
                } else {
                    at++;
                }
            }
        }
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_vm_push(vm, freya_value_int(count));
        break;
    }
    default:
        freya_vm_runtime_error(vm, span, "invalid std function");
        freya_vm_push(vm, freya_value_void());
        break;
    }
}
