#if !defined(_WIN32) && !defined(__FreeBSD__)
#define _POSIX_C_SOURCE 200809L
/* flock and INADDR_LOOPBACK are BSD extensions that a
   strict POSIX feature selection hides on FreeBSD and
   macOS. */
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <io.h>
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#if defined(__FreeBSD__)
#include <sys/sysctl.h>
#endif
#endif

#include "build_daemon_internal.h"

#if defined(_WIN32)
typedef SOCKET FreyaDaemonNativeSocket;
#else
typedef int FreyaDaemonNativeSocket;
#endif
#include "freya/build_file.h"

/* Daemon state, lock, token, and wire primitives. See
   build_daemon_internal.h. */

#ifndef FREYA_VERSION
#error "FREYA_VERSION must be defined by the build (see BUILD.bazel)"
#endif
#define FREYA_DAEMON_STRINGIFY_(value) #value
#define FREYA_DAEMON_STRINGIFY(value) \
    FREYA_DAEMON_STRINGIFY_(value)

const char *freya_daemon_version(void) {
    return FREYA_DAEMON_STRINGIFY(FREYA_VERSION);
}

static char *copy_string(const char *text) {
    char *copy = (char *)malloc(strlen(text) + 1);
    if (copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    strcpy(copy, text);
    return copy;
}

static char *copy_range(const char *text, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

int freya_daemon_paths_for_build_file(const char *build_file,
                                      FreyaDaemonPaths *paths) {
    const char *slash;
    memset(paths, 0, sizeof *paths);
    paths->build_file =
        freya_build_cli_absolute_path(build_file);
    slash = strrchr(paths->build_file, '/');
    if (slash == NULL || slash == paths->build_file) {
        paths->root = copy_string("/");
    } else {
        paths->root = copy_range(
            paths->build_file,
            (size_t)(slash - paths->build_file));
    }
    paths->state_dir =
        freya_build_join_path(paths->root, ".freya-daemon");
    if (paths->state_dir == NULL) return 0;
    paths->state_path =
        freya_build_join_path(paths->state_dir, "state");
    paths->lock_path =
        freya_build_join_path(paths->state_dir, "lock");
    paths->log_path =
        freya_build_join_path(paths->state_dir, "log");
    return paths->state_path != NULL &&
           paths->lock_path != NULL && paths->log_path != NULL;
}

void freya_daemon_paths_free(FreyaDaemonPaths *paths) {
    free(paths->root);
    free(paths->build_file);
    free(paths->state_dir);
    free(paths->state_path);
    free(paths->lock_path);
    free(paths->log_path);
    memset(paths, 0, sizeof *paths);
}

char *freya_daemon_own_executable(const char *argv0) {
#if defined(_WIN32)
    char buffer[32768];
    DWORD length = GetModuleFileNameA(NULL, buffer,
                                      sizeof buffer);
    (void)argv0;
    if (length == 0 || length >= sizeof buffer) return NULL;
    return freya_build_cli_absolute_path(buffer);
#elif defined(__linux__)
    char buffer[4096];
    ssize_t length =
        readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    (void)argv0;
    if (length <= 0) return NULL;
    buffer[length] = '\0';
    return copy_string(buffer);
#elif defined(__APPLE__)
    char buffer[4096];
    uint32_t size = sizeof buffer;
    (void)argv0;
    if (_NSGetExecutablePath(buffer, &size) != 0) return NULL;
    return freya_build_cli_absolute_path(buffer);
#elif defined(__FreeBSD__)
    char buffer[4096];
    size_t size = sizeof buffer;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1};
    (void)argv0;
    if (sysctl(mib, 4, buffer, &size, NULL, 0) != 0 ||
        size == 0) {
        return NULL;
    }
    return copy_string(buffer);
#else
    if (argv0 == NULL || argv0[0] == '\0') return NULL;
    if (strchr(argv0, '/') != NULL) {
        return freya_build_cli_absolute_path(argv0);
    }
    return NULL;
#endif
}

/* State values are percent-escaped so an executable path
   containing '=' or a newline cannot forge another field. */
static void write_escaped(FILE *file, const char *value) {
    const char *at;
    for (at = value; *at != '\0'; at++) {
        if (*at == '%') {
            fputs("%25", file);
        } else if (*at == '=') {
            fputs("%3D", file);
        } else if (*at == '\n') {
            fputs("%0A", file);
        } else if (*at == '\r') {
            fputs("%0D", file);
        } else {
            fputc((unsigned char)*at, file);
        }
    }
}

static char *decode_escaped(const char *value, size_t length) {
    char *result = (char *)malloc(length + 1);
    size_t read = 0;
    size_t written = 0;
    if (result == NULL) {
        fputs("freya: error[E1008]: out of memory\n", stderr);
        exit(2);
    }
    while (read < length) {
        if (value[read] == '%' && read + 2 < length) {
            char hex[3] = {value[read + 1], value[read + 2],
                           '\0'};
            char *end = NULL;
            long byte = strtol(hex, &end, 16);
            if (end != hex && *end == '\0' && byte > 0 &&
                byte < 256) {
                result[written++] = (char)byte;
                read += 3;
                continue;
            }
        }
        result[written++] = value[read++];
    }
    result[written] = '\0';
    return result;
}

static int is_token_text(const char *text) {
    size_t i;
    if (strlen(text) != 64) return 0;
    for (i = 0; i < 64; i++) {
        char c = text[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

int freya_daemon_read_state(const FreyaDaemonPaths *paths,
                            FreyaDaemonState *state) {
    FILE *file;
    char buffer[65536];
    size_t length;
    char *cursor;
    memset(state, 0, sizeof *state);
    file = fopen(paths->state_path, "rb");
    if (file == NULL) return 0;
    length = fread(buffer, 1, sizeof buffer - 1, file);
    if (ferror(file) || !feof(file)) {
        fclose(file);
        return 0;
    }
    fclose(file);
    buffer[length] = '\0';
    cursor = buffer;
    while (*cursor != '\0') {
        char *line_end = strchr(cursor, '\n');
        char *equals;
        size_t line_length =
            line_end == NULL ? strlen(cursor)
                             : (size_t)(line_end - cursor);
        if (line_length > 0 &&
            cursor[line_length - 1] == '\r') {
            line_length--;
        }
        equals = (char *)memchr(cursor, '=', line_length);
        if (equals != NULL) {
            size_t key_length =
                (size_t)(equals - cursor);
            char *value = decode_escaped(
                equals + 1,
                line_length - key_length - 1);
            if (key_length == 4 &&
                memcmp(cursor, "port", 4) == 0) {
                state->port = atoi(value);
                free(value);
            } else if (key_length == 3 &&
                       memcmp(cursor, "pid", 3) == 0) {
                state->pid = strtol(value, NULL, 10);
                free(value);
            } else if (key_length == 5 &&
                       memcmp(cursor, "token", 5) == 0) {
                free(state->token);
                state->token = value;
            } else if (key_length == 7 &&
                       memcmp(cursor, "version", 7) == 0) {
                free(state->version);
                state->version = value;
            } else if (key_length == 10 &&
                       memcmp(cursor, "executable", 10) == 0) {
                free(state->executable);
                state->executable = value;
            } else {
                free(value);
            }
        }
        cursor = line_end == NULL ? cursor + line_length
                                  : line_end + 1;
    }
    if (state->port < 1 || state->port > 65535 ||
        state->pid <= 0 || state->token == NULL ||
        !is_token_text(state->token) ||
        state->version == NULL || state->version[0] == '\0' ||
        state->executable == NULL ||
        state->executable[0] == '\0') {
        freya_daemon_state_free(state);
        return 0;
    }
    return 1;
}

void freya_daemon_state_free(FreyaDaemonState *state) {
    free(state->token);
    free(state->version);
    free(state->executable);
    memset(state, 0, sizeof *state);
}

int freya_daemon_write_state(const FreyaDaemonPaths *paths,
                             const FreyaDaemonState *state) {
    static unsigned long counter = 0;
    char *temporary;
    FILE *file;
    int ok;
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    if (!freya_build_make_directories(paths->state_dir)) {
        return 0;
    }
#if !defined(_WIN32)
    chmod(paths->state_dir, 0700);
#endif
    temporary =
        (char *)malloc(strlen(paths->state_path) + 64);
    if (temporary == NULL) return 0;
    snprintf(temporary, strlen(paths->state_path) + 64,
             "%s.tmp-%ld-%lu", paths->state_path, pid,
             ++counter);
    file = fopen(temporary, "wb");
    if (file == NULL) {
        free(temporary);
        return 0;
    }
    fprintf(file, "port=%d\npid=%ld\n", state->port,
            state->pid);
    fputs("token=", file);
    write_escaped(file, state->token);
    fputs("\nversion=", file);
    write_escaped(file, state->version);
    fputs("\nexecutable=", file);
    write_escaped(file, state->executable);
    fputc('\n', file);
    ok = fflush(file) == 0;
#if defined(_WIN32)
    if (ok && _commit(_fileno(file)) != 0) ok = 0;
#else
    if (ok && fsync(fileno(file)) != 0) ok = 0;
#endif
    if (fclose(file) != 0) ok = 0;
#if !defined(_WIN32)
    if (ok) chmod(temporary, 0600);
#endif
    if (ok) {
#if defined(_WIN32)
        ok = MoveFileExA(temporary, paths->state_path,
                         MOVEFILE_REPLACE_EXISTING |
                             MOVEFILE_WRITE_THROUGH) != 0;
#else
        ok = rename(temporary, paths->state_path) == 0;
#endif
    }
    if (!ok) remove(temporary);
    free(temporary);
    return ok;
}

void freya_daemon_remove_state(const FreyaDaemonPaths *paths,
                               const char *token) {
    FreyaDaemonState state;
    if (token == NULL) {
        remove(paths->state_path);
        return;
    }
    if (freya_daemon_read_state(paths, &state)) {
        if (strcmp(state.token, token) == 0) {
            remove(paths->state_path);
        }
        freya_daemon_state_free(&state);
    }
}

void *freya_daemon_lock_try(const FreyaDaemonPaths *paths,
                            int *held_by_other) {
    *held_by_other = 0;
    if (!freya_build_make_directories(paths->state_dir)) {
        return NULL;
    }
#if !defined(_WIN32)
    chmod(paths->state_dir, 0700);
    {
        int fd = open(paths->lock_path, O_CREAT | O_RDWR,
                      0600);
        if (fd < 0) return NULL;
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            if (errno == EWOULDBLOCK) *held_by_other = 1;
            close(fd);
            return NULL;
        }
        return (void *)(long)(fd + 1);
    }
#else
    {
        HANDLE handle = CreateFileA(
            paths->lock_path, GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        OVERLAPPED overlapped;
        if (handle == INVALID_HANDLE_VALUE) return NULL;
        memset(&overlapped, 0, sizeof overlapped);
        if (!LockFileEx(handle,
                        LOCKFILE_EXCLUSIVE_LOCK |
                            LOCKFILE_FAIL_IMMEDIATELY,
                        0, 1, 0, &overlapped)) {
            if (GetLastError() == ERROR_LOCK_VIOLATION) {
                *held_by_other = 1;
            }
            CloseHandle(handle);
            return NULL;
        }
        return (void *)handle;
    }
#endif
}

void freya_daemon_lock_release(void *lock) {
    if (lock == NULL) return;
#if defined(_WIN32)
    {
        OVERLAPPED overlapped;
        memset(&overlapped, 0, sizeof overlapped);
        UnlockFileEx((HANDLE)lock, 0, 1, 0, &overlapped);
        CloseHandle((HANDLE)lock);
    }
#else
    {
        int fd = (int)(long)lock - 1;
        flock(fd, LOCK_UN);
        close(fd);
    }
#endif
}

int freya_daemon_lock_is_held(const FreyaDaemonPaths *paths) {
    struct stat info;
    int held = 0;
    void *lock;
    if (stat(paths->state_dir, &info) != 0) return 0;
    lock = freya_daemon_lock_try(paths, &held);
    if (lock != NULL) {
        freya_daemon_lock_release(lock);
        return 0;
    }
    return held;
}

char *freya_daemon_new_token(void) {
    unsigned char bytes[32];
    char *token = (char *)malloc(65);
    size_t i;
    static const char hex[] = "0123456789abcdef";
    if (token == NULL) return NULL;
#if defined(_WIN32)
    {
        HCRYPTPROV provider = 0;
        if (!CryptAcquireContextA(&provider, NULL, NULL,
                                  PROV_RSA_FULL,
                                  CRYPT_VERIFYCONTEXT) ||
            !CryptGenRandom(provider, sizeof bytes, bytes)) {
            if (provider != 0) {
                CryptReleaseContext(provider, 0);
            }
            free(token);
            return NULL;
        }
        CryptReleaseContext(provider, 0);
    }
#else
    {
        FILE *file = fopen("/dev/urandom", "rb");
        size_t read;
        if (file == NULL) {
            free(token);
            return NULL;
        }
        read = fread(bytes, 1, sizeof bytes, file);
        fclose(file);
        if (read != sizeof bytes) {
            free(token);
            return NULL;
        }
    }
#endif
    for (i = 0; i < sizeof bytes; i++) {
        token[i * 2] = hex[bytes[i] >> 4];
        token[i * 2 + 1] = hex[bytes[i] & 15];
    }
    token[64] = '\0';
    return token;
}

int freya_daemon_socket_init(void) {
#if defined(_WIN32)
    static int started = 0;
    WSADATA data;
    if (started) return 1;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 0;
    started = 1;
    return 1;
#else
    signal(SIGPIPE, SIG_IGN);
    return 1;
#endif
}

FreyaDaemonSocket freya_daemon_listen(int *port_out) {
    struct sockaddr_in address;
    FreyaDaemonSocket listener;
    socklen_t length = sizeof address;
    if (!freya_daemon_socket_init()) {
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    listener = (FreyaDaemonSocket)socket(AF_INET, SOCK_STREAM,
                                         IPPROTO_TCP);
    if (listener == FREYA_DAEMON_INVALID_SOCKET) {
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = 0;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind((FreyaDaemonNativeSocket)listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen((FreyaDaemonNativeSocket)listener, 16) != 0 ||
        getsockname((FreyaDaemonNativeSocket)listener,
                    (struct sockaddr *)&address,
                    &length) != 0) {
        freya_daemon_socket_close(listener);
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    *port_out = (int)ntohs(address.sin_port);
    return listener;
}

void freya_daemon_socket_close(FreyaDaemonSocket socket) {
    if (socket == FREYA_DAEMON_INVALID_SOCKET) return;
#if defined(_WIN32)
    closesocket((SOCKET)socket);
#else
    close((int)socket);
#endif
}

void freya_daemon_socket_timeouts(FreyaDaemonSocket socket,
                                  int recv_ms, int send_ms) {
#if defined(_WIN32)
    DWORD recv_timeout = (DWORD)recv_ms;
    DWORD send_timeout = (DWORD)send_ms;
    setsockopt((SOCKET)socket, SOL_SOCKET, SO_RCVTIMEO,
               (const char *)&recv_timeout,
               sizeof recv_timeout);
    setsockopt((SOCKET)socket, SOL_SOCKET, SO_SNDTIMEO,
               (const char *)&send_timeout,
               sizeof send_timeout);
#else
    struct timeval recv_timeout;
    struct timeval send_timeout;
    recv_timeout.tv_sec = recv_ms / 1000;
    recv_timeout.tv_usec = (recv_ms % 1000) * 1000;
    send_timeout.tv_sec = send_ms / 1000;
    send_timeout.tv_usec = (send_ms % 1000) * 1000;
    setsockopt((int)socket, SOL_SOCKET, SO_RCVTIMEO,
               &recv_timeout, sizeof recv_timeout);
    setsockopt((int)socket, SOL_SOCKET, SO_SNDTIMEO,
               &send_timeout, sizeof send_timeout);
#endif
}

FreyaDaemonSocket freya_daemon_connect(int port,
                                       int timeout_ms) {
    struct sockaddr_in address;
    FreyaDaemonSocket socket_handle;
    int connected;
    if (!freya_daemon_socket_init()) {
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    socket_handle = (FreyaDaemonSocket)socket(
        AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_handle == FREYA_DAEMON_INVALID_SOCKET) {
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = htons((unsigned short)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
#if defined(_WIN32)
    {
        u_long mode = 1;
        fd_set writable;
        struct timeval timeout;
        ioctlsocket((SOCKET)socket_handle, FIONBIO, &mode);
        connected = connect((SOCKET)socket_handle,
                            (struct sockaddr *)&address,
                            sizeof address) == 0;
        if (!connected &&
            WSAGetLastError() == WSAEWOULDBLOCK) {
            FD_ZERO(&writable);
            FD_SET((SOCKET)socket_handle, &writable);
            timeout.tv_sec = timeout_ms / 1000;
            timeout.tv_usec = (timeout_ms % 1000) * 1000;
            connected =
                select(0, NULL, &writable, NULL, &timeout) >
                0;
            if (connected) {
                int error = 0;
                int error_length = sizeof error;
                connected =
                    getsockopt((SOCKET)socket_handle,
                               SOL_SOCKET, SO_ERROR,
                               (char *)&error,
                               &error_length) == 0 &&
                    error == 0;
            }
        }
        mode = 0;
        ioctlsocket((SOCKET)socket_handle, FIONBIO, &mode);
    }
#else
    {
        int flags = fcntl((int)socket_handle, F_GETFL, 0);
        fd_set writable;
        struct timeval timeout;
        fcntl((int)socket_handle, F_SETFL,
              flags | O_NONBLOCK);
        connected = connect((int)socket_handle,
                            (struct sockaddr *)&address,
                            sizeof address) == 0;
        if (!connected && errno == EINPROGRESS) {
            FD_ZERO(&writable);
            FD_SET((int)socket_handle, &writable);
            timeout.tv_sec = timeout_ms / 1000;
            timeout.tv_usec = (timeout_ms % 1000) * 1000;
            connected = select((int)socket_handle + 1, NULL,
                               &writable, NULL, &timeout) > 0;
            if (connected) {
                int error = 0;
                socklen_t error_length = sizeof error;
                connected =
                    getsockopt((int)socket_handle, SOL_SOCKET,
                               SO_ERROR, &error,
                               &error_length) == 0 &&
                    error == 0;
            }
        }
        fcntl((int)socket_handle, F_SETFL, flags);
    }
#endif
    if (!connected) {
        freya_daemon_socket_close(socket_handle);
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    return socket_handle;
}

FreyaDaemonSocket freya_daemon_accept(
    FreyaDaemonSocket listener, int timeout_ms,
    int *timed_out) {
    fd_set readable;
    struct timeval timeout;
    int ready;
    *timed_out = 0;
    FD_ZERO(&readable);
#if defined(_WIN32)
    FD_SET((SOCKET)listener, &readable);
#else
    FD_SET((int)listener, &readable);
#endif
    timeout.tv_sec = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;
    ready = select(
#if defined(_WIN32)
        0,
#else
        (int)listener + 1,
#endif
        &readable, NULL, NULL, &timeout);
    if (ready == 0) {
        *timed_out = 1;
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    if (ready < 0) {
#if !defined(_WIN32)
        if (errno == EINTR) *timed_out = 1;
#endif
        return FREYA_DAEMON_INVALID_SOCKET;
    }
    return (FreyaDaemonSocket)accept(
#if defined(_WIN32)
        (SOCKET)listener,
#else
        (int)listener,
#endif
        NULL, NULL);
}

int freya_daemon_message_add(FreyaDaemonMessage *message,
                             const char *data, size_t length) {
    char *copy;
    if (message->count == message->capacity) {
        size_t capacity =
            message->capacity == 0 ? 16 : message->capacity * 2;
        char **fields = (char **)realloc(
            message->fields, capacity * sizeof *fields);
        size_t *lengths;
        if (fields == NULL) return 0;
        message->fields = fields;
        lengths = (size_t *)realloc(
            message->lengths, capacity * sizeof *lengths);
        if (lengths == NULL) return 0;
        message->lengths = lengths;
        message->capacity = capacity;
    }
    copy = (char *)malloc(length + 1);
    if (copy == NULL) return 0;
    memcpy(copy, data, length);
    copy[length] = '\0';
    message->fields[message->count] = copy;
    message->lengths[message->count] = length;
    message->count++;
    return 1;
}

int freya_daemon_message_add_text(FreyaDaemonMessage *message,
                                  const char *text) {
    return freya_daemon_message_add(message, text,
                                    strlen(text));
}

void freya_daemon_message_free(FreyaDaemonMessage *message) {
    size_t i;
    for (i = 0; i < message->count; i++) {
        free(message->fields[i]);
    }
    free(message->fields);
    free(message->lengths);
    memset(message, 0, sizeof *message);
}

static int send_all(FreyaDaemonSocket socket_handle,
                    const char *data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        long chunk;
#if defined(_WIN32)
        chunk = send((SOCKET)socket_handle, data + sent,
                     (int)(length - sent), 0);
        if (chunk == SOCKET_ERROR) return 0;
#else
        chunk = (long)send((int)socket_handle, data + sent,
                           length - sent, 0);
        if (chunk < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
#endif
        if (chunk == 0) return 0;
        sent += (size_t)chunk;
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

static void set_recv_timeout_ms(FreyaDaemonSocket socket,
                                int recv_ms) {
#if defined(_WIN32)
    DWORD recv_timeout = (DWORD)recv_ms;
    setsockopt((SOCKET)socket, SOL_SOCKET, SO_RCVTIMEO,
               (const char *)&recv_timeout,
               sizeof recv_timeout);
#else
    struct timeval recv_timeout;
    recv_timeout.tv_sec = recv_ms / 1000;
    recv_timeout.tv_usec = (recv_ms % 1000) * 1000;
    setsockopt((int)socket, SOL_SOCKET, SO_RCVTIMEO,
               &recv_timeout, sizeof recv_timeout);
#endif
}

/* Receives exactly length bytes. deadline_abs_ms > 0
   is an absolute monotonic deadline for the whole
   message: before every recv the socket timeout
   shrinks to the time remaining, so bytes arriving
   one at a time cannot stretch the total. */
static int recv_exact(FreyaDaemonSocket socket_handle,
                      char *data, size_t length,
                      long long deadline_abs_ms) {
    size_t received = 0;
    while (received < length) {
        if (deadline_abs_ms > 0) {
            long long remaining =
                deadline_abs_ms - monotonic_ms();
            if (remaining <= 0) return 0;
            set_recv_timeout_ms(
                socket_handle,
                remaining > 3600000 ? 3600000
                                    : (int)remaining);
        }
        long chunk;
#if defined(_WIN32)
        chunk = recv((SOCKET)socket_handle, data + received,
                     (int)(length - received), 0);
        if (chunk == SOCKET_ERROR || chunk == 0) return 0;
#else
        chunk = (long)recv((int)socket_handle, data + received,
                           length - received, 0);
        if (chunk < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (chunk == 0) return 0;
#endif
        received += (size_t)chunk;
    }
    return 1;
}

int freya_daemon_message_send(FreyaDaemonSocket socket_handle,
                              const FreyaDaemonMessage *message) {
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

int freya_daemon_message_recv_bounded(
    FreyaDaemonSocket socket_handle,
    FreyaDaemonMessage *message, size_t max_field,
    size_t max_message, size_t max_fields, int deadline_ms) {
    size_t total = 0;
    long long deadline_abs_ms =
        deadline_ms > 0 ? monotonic_ms() + deadline_ms : 0;
    memset(message, 0, sizeof *message);
    for (;;) {
        char header[32];
        size_t at = 0;
        long long length;
        char *end = NULL;
        char *data;
        for (;;) {
            char byte;
            if (!recv_exact(socket_handle, &byte, 1,
                            deadline_abs_ms)) {
                freya_daemon_message_free(message);
                return 0;
            }
            if (byte == '\n') break;
            if (at + 1 >= sizeof header) {
                freya_daemon_message_free(message);
                return 0;
            }
            header[at++] = byte;
        }
        header[at] = '\0';
        length = strtoll(header, &end, 10);
        if (end == header || *end != '\0' || length < -1) {
            freya_daemon_message_free(message);
            return 0;
        }
        if (length == -1) return 1;
        if ((unsigned long long)length > max_field) {
            freya_daemon_message_free(message);
            return 0;
        }
        total += (size_t)length;
        if (total > max_message ||
            message->count >= max_fields) {
            freya_daemon_message_free(message);
            return 0;
        }
        data = (char *)malloc((size_t)length + 1);
        if (data == NULL) {
            freya_daemon_message_free(message);
            return 0;
        }
        if (!recv_exact(socket_handle, data, (size_t)length,
                        deadline_abs_ms)) {
            free(data);
            freya_daemon_message_free(message);
            return 0;
        }
        data[length] = '\0';
        if (!freya_daemon_message_add(message, data,
                                      (size_t)length)) {
            free(data);
            freya_daemon_message_free(message);
            return 0;
        }
        free(data);
    }
}

int freya_daemon_message_recv(FreyaDaemonSocket socket_handle,
                              FreyaDaemonMessage *message) {
    return freya_daemon_message_recv_bounded(
        socket_handle, message, 64 * 1024 * 1024,
        256 * 1024 * 1024, 200000, 0);
}

static int token_matches(const char *expected,
                         const char *presented,
                         size_t presented_length) {
    size_t expected_length = strlen(expected);
    size_t i;
    unsigned difference =
        (unsigned)(expected_length != presented_length);
    for (i = 0; i < expected_length; i++) {
        char c = i < presented_length ? presented[i] : '\0';
        difference |= (unsigned)(expected[i] ^ c);
    }
    return difference == 0;
}

int freya_daemon_recv_authenticated(
    FreyaDaemonSocket socket_handle, const char *token,
    int auth_deadline_ms, FreyaDaemonMessage *request) {
    FreyaDaemonMessage auth;
    FreyaDaemonMessage ack;
    memset(request, 0, sizeof *request);
    freya_daemon_socket_timeouts(socket_handle,
                                 auth_deadline_ms,
                                 auth_deadline_ms);
    if (!freya_daemon_message_recv_bounded(
            socket_handle, &auth,
            FREYA_DAEMON_MAX_AUTH_FIELD,
            FREYA_DAEMON_MAX_AUTH_MESSAGE, 3,
            auth_deadline_ms)) {
        return 0;
    }
    if (auth.count != 2 ||
        auth.lengths[0] != strlen(FREYA_DAEMON_MAGIC) ||
        memcmp(auth.fields[0], FREYA_DAEMON_MAGIC,
               auth.lengths[0]) != 0 ||
        !token_matches(token, auth.fields[1],
                       auth.lengths[1])) {
        freya_daemon_message_free(&auth);
        return 0;
    }
    freya_daemon_message_free(&auth);
    memset(&ack, 0, sizeof ack);
    freya_daemon_message_add_text(&ack, FREYA_DAEMON_MAGIC);
    freya_daemon_message_add_text(&ack, "auth-ok");
    if (!freya_daemon_message_send(socket_handle, &ack)) {
        freya_daemon_message_free(&ack);
        return 0;
    }
    freya_daemon_message_free(&ack);
    /* Authenticated: the body keeps the historical
       bounds and per-recv timeouts. The client sends
       it immediately after auth-ok, so a body that
       stalls is a broken client, not a slow build;
       the build itself streams after the request. */
    freya_daemon_socket_timeouts(socket_handle, 5000, 5000);
    return freya_daemon_message_recv(socket_handle, request);
}
