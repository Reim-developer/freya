#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include "vm/internal.h"
#include "core/util.h"

#include "core/fs_tree.h"
#include "core/utf8.h"
#include "vm/net.h"
#include "vm/platform.h"

#if defined(_MSC_VER)
/* mbedTLS PSA headers use a zero-sized array member, which
   MSVC reports as C4200 under /W4; the warning is in the
   third-party header, not in this file. */
#pragma warning(push)
#pragma warning(disable : 4200)
#endif
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#if defined(_WIN32) && !defined(S_ISDIR)
/* MSVC names the mode bits but not the POSIX test macro. */
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#endif

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* Core stdlib (std.name): file IO, stdin line, argv, env,
   time, sleep, seeded random, exit. File failures are Result
   values carrying the path and the OS error text; they are never
   runtime errors. Random is xorshift64* with a fixed default seed,
   so an unseeded program is deterministic; random.seed
   reseeds. exit sets the exited flag and stops the VM through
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

static FreyaValue std_error(FreyaVm *vm, size_t enum_index,
                            const char *message) {
    return freya_vm_result_value(vm, enum_index, 0,
                        freya_value_string(message,
                                           strlen(message)));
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

/* Failure value naming the path and the OS reason, the shape
   fs::read already used; saved_errno is captured by the
   caller immediately after the failing call, before any
   cleanup can replace it. A zero saved_errno means the
   failure had no OS reason (a size limit, a hash failure),
   and fallback names it instead. */
static FreyaValue fs_error(FreyaVm *vm, size_t enum_index,
                           const char *path, int saved_errno,
                           const char *fallback) {
    if (path == NULL) {
        return std_error(vm, enum_index, "out of memory");
    }
    return freya_vm_result_value(
        vm, enum_index, 0,
        error_string(path, strlen(path),
                     saved_errno != 0 ? strerror(saved_errno)
                                      : fallback));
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
        result = freya_vm_result_value(
            vm, enum_index, 0,
            error_string(path_value.string->data,
                         path_value.string->length, "out of memory"));
        freya_value_release(path_value);
        return result;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        result = freya_vm_result_value(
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
                result = freya_vm_result_value(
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
                result = freya_vm_result_value(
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
            result = freya_vm_result_value(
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
           a Failure, never a lossy conversion. */
        result = freya_vm_result_value(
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
    result = freya_vm_result_value(vm, enum_index, 1,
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
        result = freya_vm_result_value(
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
            result = freya_vm_result_value(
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
        result = freya_vm_result_value(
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
        result = freya_vm_result_value(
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
        result = freya_vm_result_value(
            vm, enum_index, 0,
            error_string(path, strlen(path), strerror(errno)));
        free(expanded);
        free(path);
        freya_value_release(path_value);
        freya_value_release(content);
        return result;
    }
    /* Success is the byte count on disk, after any translation. */
    result = freya_vm_result_value(vm, enum_index, 1,
                          freya_value_integer((int64_t)length));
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
        return freya_vm_option_value(vm, enum_index, 0, freya_value_void());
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
                return freya_vm_option_value(vm, enum_index, 0,
                                    freya_value_void());
            }
            buffer = grown;
        }
        buffer[length++] = (char)c;
    }
    if (c == EOF && length == 0) {
        free(buffer);
        return freya_vm_option_value(vm, enum_index, 0, freya_value_void());
    }
    if (!freya_utf8_is_valid(buffer, length)) {
        freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
                               "io::read_line input is not valid "
                               "UTF-8");
        free(buffer);
        return freya_vm_option_value(vm, enum_index, 0, freya_value_void());
    }
    result = freya_vm_option_value(vm, enum_index, 1,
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


/* SHA-256 and HMAC run in the support library (src/net/
   crypto.c) through mbedTLS; no hand-rolled cryptography. */
static FreyaValue hex_value(const unsigned char *bytes,
                            size_t length) {
    char *text = (char *)malloc(length * 2 + 1);
    FreyaValue value;
    if (text == NULL) {
        return freya_value_string("", 0);
    }
    freya_hex_encode(bytes, length, text);
    value = freya_value_string(text, length * 2);
    free(text);
    return value;
}


/* Recursive remove: a missing path is success, matching
   Rust fs::remove_dir_all callers that clean up first. */
static int fs_remove_all_path(const char *path) {
    return freya_remove_tree(path);
}

static int fs_mkdir_all_path(const char *path) {
    char buffer[4096];
    size_t length = strlen(path);
    size_t i;
    struct stat info;
    if (length == 0) {
        errno = ENOENT;
        return 0;
    }
    if (length >= sizeof buffer) {
        errno = ENAMETOOLONG;
        return 0;
    }
    memcpy(buffer, path, length + 1);
    for (i = 1; i <= length; i++) {
        if (buffer[i] == '/' || buffer[i] == '\\' ||
            buffer[i] == '\0') {
            char saved = buffer[i];
            buffer[i] = '\0';
            if (buffer[0] != '\0' &&
                !(length >= 2 && buffer[1] == ':' && i == 2)) {
                if (stat(buffer, &info) != 0) {
#if defined(_WIN32)
                    if (_mkdir(buffer) != 0) return 0;
#else
                    if (mkdir(buffer, 0777) != 0) return 0;
#endif
                } else if (!S_ISDIR(info.st_mode)) {
                    errno = EEXIST;
                    return 0;
                }
            }
            buffer[i] = saved;
        }
    }
    return 1;
}

#if defined(_WIN32)
/* The Win32 file-time calls report through GetLastError,
   not errno; map the common codes so the Failure text names
   the same reason strerror would on POSIX. */
static void fs_win32_errno(void) {
    DWORD error = GetLastError();
    errno = error == ERROR_FILE_NOT_FOUND ||
                    error == ERROR_PATH_NOT_FOUND
                ? ENOENT
                : error == ERROR_ACCESS_DENIED ? EACCES
                                               : EIO;
}
#endif

static int fs_modified_ms_path(const char *path, int64_t *out) {
#if defined(_WIN32)
    /* The MSVC CRT stat reports st_mtime in local time, so a
       runner east of UTC reads every stamp hours behind the
       FILETIME set_modified_ms wrote. Read the FILETIME
       itself, which is UTC, and convert its epoch. */
    WIN32_FILE_ATTRIBUTE_DATA data;
    ULARGE_INTEGER ticks;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard,
                              &data)) {
        fs_win32_errno();
        return 0;
    }
    ticks.LowPart = data.ftLastWriteTime.dwLowDateTime;
    ticks.HighPart = data.ftLastWriteTime.dwHighDateTime;
    *out = (int64_t)(ticks.QuadPart / 10000ULL) -
           11644473600000LL;
    return 1;
#else
    struct stat info;
    if (stat(path, &info) != 0) return 0;
#if defined(__APPLE__)
    *out = (int64_t)info.st_mtimespec.tv_sec * 1000 +
           info.st_mtimespec.tv_nsec / 1000000;
#else
    *out = (int64_t)info.st_mtim.tv_sec * 1000 +
           info.st_mtim.tv_nsec / 1000000;
#endif
    return 1;
#endif
}

static int fs_set_modified_ms_path(const char *path, int64_t ms) {
#if defined(_WIN32)
    HANDLE handle = CreateFileA(
        path, FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    FILETIME written;
    ULARGE_INTEGER ticks;
    int ok;
    if (handle == INVALID_HANDLE_VALUE) {
        fs_win32_errno();
        return 0;
    }
    /* Unix epoch to FILETIME epoch: 11644473600 seconds. */
    ticks.QuadPart =
        (ULONGLONG)(ms + 11644473600000LL) * 10000ULL;
    written.dwLowDateTime = ticks.LowPart;
    written.dwHighDateTime = ticks.HighPart;
    ok = SetFileTime(handle, NULL, NULL, &written) != 0;
    if (!ok) {
        fs_win32_errno();
    }
    CloseHandle(handle);
    return ok;
#else
    struct timespec times[2];
    times[0].tv_sec = (time_t)(ms / 1000);
    times[0].tv_nsec = (long)(ms % 1000) * 1000000L;
    times[1] = times[0];
    return utimensat(AT_FDCWD, path, times, 0) == 0;
#endif
}



void freya_vm_call_std(FreyaVm *vm, FreyaStdFn id, size_t argc,
                       size_t enum_index, FreyaSpan span) {
    /* Sized for the widest call: a 63-case select carries
       four descriptor values per case. */
    FreyaValue args[252];
    size_t i;
    for (i = argc; i > 0; i--) {
        args[i - 1] = freya_vm_pop(vm);
    }
    switch (id) {
    case FREYA_STD_REFLECT_TYPE_NAMES:
    case FREYA_STD_REFLECT_TYPE_INFO:
    case FREYA_STD_REFLECT_TYPE_NAME:
    case FREYA_STD_REFLECT_GET_FIELD:
    case FREYA_STD_REFLECT_CALL_DYNAMIC:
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
                                     "io::read_line")) {
            freya_vm_push(vm, freya_value_void());
        } else {
            freya_vm_push(vm, std_read_line(vm, enum_index, span));
        }
        break;
    case FREYA_STD_ARGS: {
        FreyaValue array;
        if (!freya_vm_has_capability(vm, FREYA_CAP_ENV, span,
                                     "args")) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        array =
            freya_value_array(vm->options.program_arg_count);
        for (i = 0; i < vm->options.program_arg_count; i++) {
            const char *arg = vm->options.program_args[i];
            if (!freya_utf8_is_valid(arg, strlen(arg))) {
                freya_vm_runtime_error(
                    vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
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
                                     "env")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        name = path_copy(&args[0]);
        const char *value = name == NULL ? NULL : getenv(name);
        if (value == NULL) {
            freya_vm_push(vm, freya_vm_option_value(vm, enum_index, 0,
                                           freya_value_void()));
        } else if (!freya_utf8_is_valid(value, strlen(value))) {
            freya_vm_runtime_error(
                vm, span, FREYA_DIAG_RUNTIME_CONVERSION,
                "environment value is not valid UTF-8");
            freya_vm_push(vm, freya_vm_option_value(vm, enum_index, 0,
                                           freya_value_void()));
        } else {
            freya_vm_push(
                vm, freya_vm_option_value(vm, enum_index, 1,
                                 freya_value_string(value,
                                                    strlen(value))));
        }
        free(name);
        freya_value_release(args[0]);
        break;
    }
    case FREYA_STD_ENV_OS:
    case FREYA_STD_ENV_ARCH: {
        /* Platform identity is part of the environment a
           host may withhold, so it carries the same
           capability as reading a variable. The names are
           the documented std/env set. */
        const char *name;
        if (!freya_vm_has_capability(
                vm, FREYA_CAP_ENV, span,
                id == FREYA_STD_ENV_OS ? "env.os" : "env.arch")) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        if (id == FREYA_STD_ENV_OS) {
#if defined(_WIN32)
            name = "windows";
#elif defined(__APPLE__)
            name = "macos";
#elif defined(__linux__)
            name = "linux";
#elif defined(__FreeBSD__)
            name = "freebsd";
#elif defined(__NetBSD__)
            name = "netbsd";
#elif defined(__OpenBSD__)
            name = "openbsd";
#elif defined(__DragonFly__)
            name = "dragonfly";
#else
            name = "unknown";
#endif
        } else {
#if defined(__x86_64__) || defined(_M_X64)
            name = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
            name = "aarch64";
#elif defined(__i386__) || defined(_M_IX86)
            name = "x86";
#elif defined(__arm__) || defined(_M_ARM)
            name = "arm";
#elif defined(__riscv) && __riscv_xlen == 64
            name = "riscv64";
#else
            name = "unknown";
#endif
        }
        freya_vm_push(vm,
                      freya_value_string(name, strlen(name)));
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
        int64_t ms = args[0].integer_value;
        freya_value_release(args[0]);
        if (ms < 0) {
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_ARITHMETIC,
                                   "time::sleep_ms duration is negative");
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
        vm->rng_state = args[0].integer_value == 0
                            ? UINT64_C(0x9E3779B97F4A7C15)
                            : (uint64_t)args[0].integer_value;
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_STD_RANDOM_INTEGER: {
        int64_t min = args[0].integer_value;
        int64_t max = args[1].integer_value;
        uint64_t range;
        uint64_t draw;
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (min > max) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_ARITHMETIC,
                    "random::integer minimum exceeds maximum");
            freya_vm_push(vm, freya_value_integer(0));
            break;
        }
        range = (uint64_t)max - (uint64_t)min + 1;
        if (range == 0) {
            /* Full int64 range. */
            draw = random_next(vm);
            freya_vm_push(vm, freya_value_integer((int64_t)draw));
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
            vm, freya_value_integer((int64_t)((uint64_t)min + draw % range)));
        break;
    }
    case FREYA_STD_STRING_FROM_BYTES: {
        FreyaValue bytes = args[0];
        size_t length = bytes.array->length;
        char *buffer = (char *)malloc(length == 0 ? 1 : length);
        int ok = buffer != NULL;
        for (i = 0; ok && i < length; i++) {
            int64_t byte = bytes.array->items[i].integer_value;
            if (byte < 0 || byte > 255) {
                ok = 0;
            } else {
                buffer[i] = (char)byte;
            }
        }
        if (ok && !freya_utf8_is_valid(buffer, length)) ok = 0;
        if (!ok) {
            freya_vm_push(
                vm, freya_vm_result_value(vm, enum_index, 0,
                                 freya_value_string("invalid UTF-8", 13)));
        } else {
            freya_vm_push(vm, freya_vm_result_value(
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
                                     "exit")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        vm->exited = 1;
        vm->exit_code = (int)args[0].integer_value;
        /* Stop through the failed path so every caller, adapter,
           and JIT helper unwinds; no diagnostic is recorded. */
        vm->failed = 1;
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_STD_ASYNC_SLEEP: {
        int64_t ms = args[0].integer_value;
        freya_value_release(args[0]);
        if (ms < 0) {
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_ARITHMETIC,
                    "asynchronous::sleep duration is negative");
            freya_vm_push(vm, freya_value_void());
            break;
        }
        {
            /* Clamp instead of overflowing: a huge sleep
               waits, it does not wrap into the past. The
               reactor re-arms its timer at a cap, so the
               clamped deadline is honored. */
            int64_t now = freya_now_ms();
            int64_t deadline =
                ms > INT64_MAX - now ? INT64_MAX : now + ms;
            freya_vm_push(vm, freya_vm_future_primitive(
                                  vm, 1,
                                  freya_value_integer(deadline),
                                  enum_index));
        }
        break;
    }
    case FREYA_STD_ASYNC_YIELD:
        freya_vm_push(vm, freya_vm_future_primitive(
                              vm, 2, freya_value_void(), enum_index));
        break;
    case FREYA_STD_ASYNC_SPAWN_TASK:
        freya_vm_push(vm, freya_vm_spawn(vm, args[0], span));
        break;
    case FREYA_STD_ASYNC_BLOCK_ON_TASK:
        freya_vm_push(vm, freya_vm_block_on(vm, args[0], span));
        break;
    case FREYA_STD_ASYNC_DETACH_TASK:
        freya_vm_detach_task(vm, args[0]);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_STD_ASYNC_DETACH_GROUP:
        freya_vm_detach_group(vm, args[0], span);
        freya_vm_push(vm, freya_value_void());
        break;
    case FREYA_STD_ASYNC_TASK_GROUP_NEW:
        freya_vm_push(vm, freya_value_integer(
                              freya_vm_task_group_new(vm)));
        break;
    case FREYA_STD_ASYNC_TASK_GROUP_SPAWN: {
        int64_t handle = args[0].integer_value;
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_vm_task_group_spawn(
                              vm, handle, args[1], span));
        break;
    }
    case FREYA_STD_ASYNC_TASK_GROUP_JOIN: {
        int64_t handle = args[0].integer_value;
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_vm_task_group_join(vm, handle, span));
        break;
    }
    case FREYA_STD_CHANNEL:
        freya_vm_push(vm, freya_vm_channel_new(
                              vm, args[0].integer_value, span));
        freya_value_release(args[0]);
        break;
    case FREYA_STD_CHANNEL_UNBOUNDED:
        freya_vm_push(vm, freya_vm_channel_unbounded());
        break;
    case FREYA_STD_SELECT:
        freya_vm_push(vm, freya_vm_select_blocking(vm, args, argc,
                                                   span));
        break;
    case FREYA_STD_SELECT_ASYNC: {
        void *select = freya_vm_select_create(vm, args, argc, span);
        if (select == NULL) {
            freya_vm_push(vm, freya_value_void());
            break;
        }
        freya_vm_push(vm, freya_vm_future_primitive(
                              vm, 8, freya_value_ptr(select),
                              enum_index));
        break;
    }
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
                                     "fs::read_asynchronous")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        freya_vm_push(vm, freya_vm_future_primitive(vm, 4, args[0],
                                                    enum_index));
        break;
    case FREYA_STD_ASYNC_SEND: {
        /* Aux is [channel, value, pending], retained until the
           send lands or the channel closes; pending is the
           native pending-send handle once begun, else 0. */
        FreyaValue aux = freya_value_array(3);
        aux.array->items[0] = args[0];
        aux.array->items[1] = args[1];
        aux.array->items[2] = freya_value_integer(0);
        freya_vm_push(vm, freya_vm_future_primitive(vm, 5, aux,
                                                    enum_index));
        break;
    }
    case FREYA_STD_ASYNC_WRITE_FILE: {
        FreyaValue aux;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "fs::write_asynchronous")) {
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
    case FREYA_STD_FFI_READ_INTEGER:
    case FREYA_STD_FFI_WRITE_INTEGER:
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
                                     "fs::exists")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
        freya_vm_push(vm, freya_value_boolean(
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
        int saved = 0;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std filesystem")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
        if (path == NULL) {
            ok = 0;
        } else if (id == FREYA_STD_FS_REMOVE) {
            ok = remove(path) == 0;
            if (!ok) {
#if defined(_WIN32)
                ok = _rmdir(path) == 0;
#else
                ok = rmdir(path) == 0;
#endif
                saved = errno;
            }
        } else {
#if defined(_WIN32)
            ok = _mkdir(path) == 0;
#else
            ok = mkdir(path, 0777) == 0;
#endif
            saved = errno;
        }
        freya_vm_push(
            vm, ok ? freya_vm_result_value(vm, enum_index, 1,
                                  freya_value_integer(0))
                   : fs_error(vm, enum_index, path, saved,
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
        int saved = 0;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "fs::read_dir")) {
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
            if (handle == INVALID_HANDLE_VALUE) {
                DWORD error = GetLastError();
                saved = error == ERROR_FILE_NOT_FOUND ||
                                error == ERROR_PATH_NOT_FOUND
                            ? ENOENT
                            : error == ERROR_ACCESS_DENIED
                                  ? EACCES
                                  : EIO;
            }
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
            if (dir == NULL) {
                saved = errno;
            }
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
        freya_vm_push(
            vm, ok ? freya_vm_result_value(vm, enum_index, 1,
                                           array)
                   : (freya_value_release(array),
                      fs_error(vm, enum_index, path, saved,
                               "cannot read directory")));
        free(path);
        freya_value_release(args[0]);
        break;
    }
    case FREYA_STD_FS_READ_BYTES:
    case FREYA_STD_FS_WRITE_BYTES:
    case FREYA_STD_FS_REMOVE_ALL:
    case FREYA_STD_FS_RENAME:
    case FREYA_STD_FS_IS_DIR:
    case FREYA_STD_FS_MKDIR_ALL:
    case FREYA_STD_FS_MODIFIED_MS:
    case FREYA_STD_FS_SET_MODIFIED_MS: {
        char *path;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "std filesystem")) {
            size_t k;
            for (k = 0; k < argc; k++) {
                freya_value_release(args[k]);
            }
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
        if (id == FREYA_STD_FS_IS_DIR) {
            struct stat info;
            freya_vm_push(vm, freya_value_boolean(
                                  path != NULL &&
                                  stat(path, &info) == 0 &&
                                  S_ISDIR(info.st_mode)));
        } else if (id == FREYA_STD_FS_READ_BYTES) {
            FILE *file = path == NULL ? NULL : fopen(path, "rb");
            int saved = errno;
            if (file == NULL) {
                freya_vm_push(vm, fs_error(vm, enum_index, path,
                                           saved,
                                           "cannot open file"));
            } else {
                FreyaValue array = freya_value_array(0);
                size_t count = 0;
                size_t capacity = 0;
                unsigned char buffer[65536];
                size_t got;
                int failed = 0;
                const char *fallback = "read error";
                saved = 0;
                while ((got = fread(buffer, 1, sizeof buffer,
                                    file)) > 0) {
                    size_t k;
                    if (count + got > FREYA_STD_FILE_LIMIT) {
                        failed = 1;
                        fallback =
                            "file is larger than the 64 MiB "
                            "read limit";
                        break;
                    }
                    if (count + got > capacity) {
                        size_t grown_capacity =
                            capacity == 0 ? 8192 : capacity;
                        FreyaValue grown;
                        while (grown_capacity < count + got) {
                            grown_capacity *= 2;
                        }
                        grown = freya_value_array(grown_capacity);
                        memcpy(grown.array->items,
                               array.array->items,
                               count * sizeof *grown.array->items);
                        memset(array.array->items, 0,
                               count * sizeof *array.array->items);
                        freya_value_release(array);
                        array = grown;
                        capacity = grown_capacity;
                    }
                    for (k = 0; k < got; k++) {
                        array.array->items[count++] =
                            freya_value_integer(buffer[k]);
                    }
                }
                if (ferror(file)) {
                    failed = 1;
                    saved = errno;
                }
                fclose(file);
                array.array->length = count;
                freya_vm_push(
                    vm, failed ? (freya_value_release(array),
                                  fs_error(vm, enum_index, path,
                                           saved, fallback))
                               : freya_vm_result_value(vm, enum_index,
                                                       1, array));
            }
        } else if (id == FREYA_STD_FS_WRITE_BYTES) {
            FILE *file = path == NULL ? NULL : fopen(path, "wb");
            int ok = file != NULL;
            int saved = errno;
            const char *fallback = "cannot open file";
            char range_reason[128];
            size_t k;
            if (ok) {
                for (k = 0; k < args[1].array->length; k++) {
                    int64_t byte =
                        args[1].array->items[k].integer_value;
                    if (byte < 0 || byte > 255) {
                        snprintf(range_reason,
                                 sizeof range_reason,
                                 "byte value %lld at index %zu "
                                 "is outside 0..255",
                                 (long long)byte, k);
                        fallback = range_reason;
                        saved = 0;
                        ok = 0;
                        break;
                    }
                    if (fputc((int)byte, file) == EOF) {
                        saved = errno;
                        fallback = "write error";
                        ok = 0;
                        break;
                    }
                }
                if (fclose(file) != 0 && ok) {
                    saved = errno;
                    fallback = "write error";
                    ok = 0;
                }
            }
            freya_vm_push(
                vm, ok ? freya_vm_result_value(
                             vm, enum_index, 1,
                             freya_value_integer(
                                 (int64_t)args[1].array->length))
                       : fs_error(vm, enum_index, path, saved,
                                  fallback));
        } else if (id == FREYA_STD_FS_RENAME) {
            char *target = path_copy(&args[1]);
            int ok = path != NULL && target != NULL &&
                     rename(path, target) == 0;
            int saved = errno;
            if (ok) {
                freya_vm_push(vm, freya_vm_result_value(
                                      vm, enum_index, 1,
                                      freya_value_integer(0)));
            } else if (path == NULL || target == NULL) {
                freya_vm_push(vm, std_error(vm, enum_index,
                                            "out of memory"));
            } else {
                char reason[1024];
                snprintf(reason, sizeof reason,
                         "cannot rename to '%s': %s", target,
                         saved != 0
                             ? strerror(saved)
                             : "filesystem operation failed");
                freya_vm_push(
                    vm, freya_vm_result_value(
                            vm, enum_index, 0,
                            error_string(path, strlen(path),
                                         reason)));
            }
            free(target);
        } else if (id == FREYA_STD_FS_MODIFIED_MS) {
            int64_t ms = 0;
            int ok = path != NULL &&
                     fs_modified_ms_path(path, &ms);
            int saved = errno;
            freya_vm_push(
                vm, ok ? freya_vm_result_value(vm, enum_index, 1,
                                               freya_value_integer(ms))
                       : fs_error(vm, enum_index, path, saved,
                                  "cannot read modification "
                                  "time"));
        } else if (id == FREYA_STD_FS_SET_MODIFIED_MS) {
            int ok = path != NULL &&
                     fs_set_modified_ms_path(path,
                                             args[1].integer_value);
            int saved = errno;
            freya_vm_push(
                vm, ok ? freya_vm_result_value(vm, enum_index, 1,
                                               freya_value_integer(0))
                       : fs_error(vm, enum_index, path, saved,
                                  "cannot set modification "
                                  "time"));
        } else {
            int ok = path != NULL &&
                     (id == FREYA_STD_FS_REMOVE_ALL
                          ? fs_remove_all_path(path)
                          : fs_mkdir_all_path(path));
            int saved = errno;
            freya_vm_push(
                vm, ok ? freya_vm_result_value(vm, enum_index, 1,
                                               freya_value_integer(0))
                       : fs_error(vm, enum_index, path, saved,
                                  "filesystem operation "
                                  "failed"));
        }
        free(path);
        {
            size_t k;
            for (k = 0; k < argc; k++) {
                freya_value_release(args[k]);
            }
        }
        break;
    }
    case FREYA_STD_ENV_SET: {
        char *name;
        char *value;
        if (!freya_vm_has_capability(vm, FREYA_CAP_ENV, span,
                                     "env.set")) {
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
        /* The same status convention as Command's Output:
           Success is the shell's exit code, or -1 when a signal
           killed the shell (the signal number itself needs
           Command). The raw system() wait status never
           leaks: exit 3 was Success(768) and SIGSEGV was Success(11).
           Failure is only for a shell that cannot start, or a
           command string whose embedded NUL byte would
           silently truncate it. A missing command is the
           shell's own exit code (127 on POSIX), not Failure. */
        char *command;
        int status;
        int saved_errno;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "process::run_shell")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        if (memchr(args[0].string->data, '\0',
                   args[0].string->length) != NULL) {
            freya_value_release(args[0]);
            freya_vm_push(
                vm, std_error(vm, enum_index,
                              "process::run_shell command "
                              "contains a NUL byte"));
            break;
        }
        command = path_copy(&args[0]);
        errno = 0;
        status = command == NULL ? -1 : system(command);
        saved_errno = command == NULL ? 0 : errno;
        free(command);
        freya_value_release(args[0]);
        if (status == -1) {
            char message[256];
            snprintf(message, sizeof message,
                     "process::run_shell could not start a "
                     "shell: %s",
                     saved_errno == 0
                         ? "out of memory"
                         : strerror(saved_errno));
            freya_vm_push(vm,
                          std_error(vm, enum_index, message));
            break;
        }
#if defined(_WIN32)
        /* Windows system() returns the exit code itself. */
        freya_vm_push(vm, freya_vm_result_value(
                              vm, enum_index, 1,
                              freya_value_integer(status)));
#else
        if (WIFEXITED(status)) {
            freya_vm_push(
                vm, freya_vm_result_value(
                        vm, enum_index, 1,
                        freya_value_integer(WEXITSTATUS(status))));
        } else if (WIFSIGNALED(status)) {
            freya_vm_push(vm, freya_vm_result_value(
                                  vm, enum_index, 1,
                                  freya_value_integer(-1)));
        } else {
            freya_vm_push(
                vm, std_error(vm, enum_index,
                              "process::run_shell shell did "
                              "not exit normally"));
        }
#endif
        break;
    }
    case FREYA_STD_CRYPTO_SHA256: {
        char hex[65];
        freya_crypto_sha256_hex(
            (const unsigned char *)args[0].string->data,
            args[0].string->length, hex);
        freya_value_release(args[0]);
        freya_vm_push(vm, freya_value_string(hex, 64));
        break;
    }
    case FREYA_STD_CRYPTO_SHA256_FILE: {
        char hex[65];
        char *path;
        int ok;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "crypto::sha256_file")) {
            freya_value_release(args[0]);
            freya_vm_push(vm, freya_value_void());
            break;
        }
        path = path_copy(&args[0]);
        ok = path != NULL &&
             freya_crypto_sha256_file_hex(path, hex);
        {
            int saved = errno;
            freya_value_release(args[0]);
            if (!ok) {
                freya_vm_push(
                    vm, fs_error(vm, enum_index, path, saved,
                                 "hashing failed"));
                free(path);
                break;
            }
        }
        free(path);
        freya_vm_push(vm, freya_vm_result_value(
                              vm, enum_index, 1,
                              freya_value_string(hex, 64)));
        break;
    }
    case FREYA_STD_CRYPTO_HMAC_SHA256: {
        char hex[65];
        int ok = freya_crypto_hmac_sha256_hex(
            (const unsigned char *)args[0].string->data,
            args[0].string->length,
            (const unsigned char *)args[1].string->data,
            args[1].string->length, hex);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        if (!ok) {
            freya_vm_runtime_error(vm, span, FREYA_DIAG_RUNTIME_RESOURCE,
                                   "crypto::hmac_sha256 failed");
            freya_vm_push(vm, freya_value_string("", 0));
            break;
        }
        freya_vm_push(vm, freya_value_string(hex, 64));
        break;
    }
    case FREYA_STD_RANDOM_BYTES: {
        int64_t count = args[0].integer_value;
        unsigned char *bytes;
        mbedtls_entropy_context entropy;
        mbedtls_ctr_drbg_context drbg;
        int ok;
        freya_value_release(args[0]);
        if (count < 0 || count > 1048576) {
            freya_vm_runtime_error(
                vm, span, FREYA_DIAG_RUNTIME_RESOURCE,
                "crypto::random_bytes count must be between 0 and "
                "1048576");
            freya_vm_push(vm, freya_value_string("", 0));
            break;
        }
        bytes = (unsigned char *)malloc(count == 0 ? 1 : (size_t)count);
        if (bytes == NULL) {
            freya_vm_runtime_error(vm, span,
                FREYA_DIAG_RUNTIME_RESOURCE, "out of memory");
            freya_vm_push(vm, freya_value_string("", 0));
            break;
        }
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        ok = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func,
                                   &entropy,
                                   (const unsigned char *)"freya-random",
                                   12) == 0 &&
             mbedtls_ctr_drbg_random(&drbg, bytes,
                                     (size_t)count) == 0;
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
        if (!ok) {
            /* Never fall back to the seeded PRNG for bytes the
               caller asked to be cryptographic. */
            free(bytes);
            freya_vm_runtime_error(
                vm, span,
                    FREYA_DIAG_RUNTIME_RESOURCE,
                    "crypto::random_bytes entropy source failed");
            freya_vm_push(vm, freya_value_string("", 0));
            break;
        }
        freya_vm_push(vm, hex_value(bytes, (size_t)count));
        free(bytes);
        break;
    }
    case FREYA_STD_PROCESS_COMMAND:
    case FREYA_STD_PROCESS_SPAWN:
    case FREYA_STD_PROCESS_SPAWN_PIPED:
    case FREYA_STD_PROCESS_WRITE_STDIN:
    case FREYA_STD_PROCESS_READ_PIPE:
    case FREYA_STD_PROCESS_CLOSE_STDIN:
    case FREYA_STD_PROCESS_WAIT:
    case FREYA_STD_PROCESS_KILL:
    case FREYA_STD_PROCESS_ID:
        freya_vm_push(vm, freya_vm_process_call(vm, id, argc,
                                                enum_index, args,
                                                span));
        break;
    case FREYA_STD_TCP_CONNECT:
    case FREYA_STD_TCP_LISTEN:
    case FREYA_STD_TCP_ACCEPT:
    case FREYA_STD_TCP_READ:
    case FREYA_STD_TCP_WRITE:
    case FREYA_STD_TCP_READ_BYTES:
    case FREYA_STD_TCP_WRITE_BYTES:
    case FREYA_STD_TCP_CLOSE:
    case FREYA_STD_TLS_LISTEN:
    case FREYA_STD_TLS_ACCEPT:
    case FREYA_STD_TLS_READ:
    case FREYA_STD_TLS_WRITE:
    case FREYA_STD_TLS_READ_BYTES:
    case FREYA_STD_TLS_WRITE_BYTES:
    case FREYA_STD_TLS_CLOSE:
    case FREYA_STD_TCP_LOCAL_PORT:
    case FREYA_STD_TLS_LOCAL_PORT:
    case FREYA_STD_HTTP_GET:
    case FREYA_STD_HTTPS_GET:
    case FREYA_STD_HTTPS_GET_CA:
    case FREYA_STD_HTTP_REQUEST:
    case FREYA_STD_HTTP_REQUEST_FULL:
        /* Networking lives in vm_net.c and vm_http.c; the call
           consumes the args. */
        freya_vm_push(vm, freya_vm_net_call(vm, id, argc,
                                            enum_index, args, span));
        break;
    case FREYA_STD_ASYNC_HTTPS_GET:
    case FREYA_STD_ASYNC_HTTPS_GET_CA:
    case FREYA_STD_ASYNC_HTTP_REQUEST:
    case FREYA_STD_ASYNC_HTTP_REQUEST_FULL: {
        /* Aux is the argument list itself: [url, ca_pem] for
           the legacy GET forms (an empty ca_pem means system
           roots), or the twenty-one http_request arguments,
           plus
           a trailing full-result flag for
           async_http_request_full. The fetch queues on the
           libuv threadpool (vm_async.c), so the event loop
           never blocks on the network. */
        FreyaValue aux;
        size_t arg_index;
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std asynchronous networking")) {
            for (arg_index = 0; arg_index < argc; arg_index++) {
                freya_value_release(args[arg_index]);
            }
            freya_vm_push(vm, freya_value_void());
            break;
        }
        if (id == FREYA_STD_ASYNC_HTTP_REQUEST ||
            id == FREYA_STD_ASYNC_HTTP_REQUEST_FULL) {
            int full = id == FREYA_STD_ASYNC_HTTP_REQUEST_FULL;
            aux = freya_value_array(argc + (full ? 1 : 0));
            for (arg_index = 0; arg_index < argc; arg_index++) {
                aux.array->items[arg_index] = args[arg_index];
            }
            if (full) {
                aux.array->items[argc] = freya_value_boolean(1);
            }
        } else {
            aux = freya_value_array(2);
            aux.array->items[0] = args[0];
            aux.array->items[1] =
                id == FREYA_STD_ASYNC_HTTPS_GET_CA
                    ? args[1]
                    : freya_value_string("", 0);
        }
        freya_vm_push(vm, freya_vm_future_primitive(vm, 7, aux,
                                                    enum_index));
        break;
    }

    case FREYA_STD_ASYNC_TCP_CONNECT:
    case FREYA_STD_ASYNC_TCP_READ:
    case FREYA_STD_ASYNC_TCP_WRITE:
    case FREYA_STD_ASYNC_TCP_READ_BYTES:
    case FREYA_STD_ASYNC_TCP_WRITE_BYTES:
    case FREYA_STD_ASYNC_TCP_ACCEPT: {
        /* Aux is the argument list; the first poll converts
           it to the operation state (vm_tcp_async.c), so
           calling the async form never blocks and never
           starts the operation before it is awaited or
           spawned, like every other primitive future. */
        FreyaValue aux;
        size_t arg_index;
        int primitive;
        if (!freya_vm_has_capability(vm, FREYA_CAP_NET, span,
                                     "std asynchronous networking")) {
            for (arg_index = 0; arg_index < argc; arg_index++) {
                freya_value_release(args[arg_index]);
            }
            freya_vm_push(vm, freya_value_void());
            break;
        }
        aux = freya_value_array(argc);
        for (arg_index = 0; arg_index < argc; arg_index++) {
            aux.array->items[arg_index] = args[arg_index];
        }
        primitive = id == FREYA_STD_ASYNC_TCP_CONNECT
                        ? FREYA_PRIM_TCP_CONNECT
                    : id == FREYA_STD_ASYNC_TCP_READ
                        ? FREYA_PRIM_TCP_READ
                    : id == FREYA_STD_ASYNC_TCP_WRITE
                        ? FREYA_PRIM_TCP_WRITE
                    : id == FREYA_STD_ASYNC_TCP_READ_BYTES
                        ? FREYA_PRIM_TCP_READ_BYTES
                    : id == FREYA_STD_ASYNC_TCP_WRITE_BYTES
                        ? FREYA_PRIM_TCP_WRITE_BYTES
                        : FREYA_PRIM_TCP_ACCEPT;
        freya_vm_push(vm, freya_vm_future_primitive(
                              vm, primitive, aux, enum_index));
        break;
    }
    case FREYA_STD_ASYNC_PROCESS_COMMAND:
    case FREYA_STD_ASYNC_PROCESS_SPAWN:
    case FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED:
    case FREYA_STD_ASYNC_PROCESS_WAIT:
    case FREYA_STD_ASYNC_PROCESS_WRITE_STDIN:
    case FREYA_STD_ASYNC_PROCESS_READ_PIPE: {
        /* Aux is the argument list, in the synchronous
           builtin shape; the first poll converts it to the
           operation state (vm_process_async.c), so calling
           the async form never spawns before it is awaited
           or spawned, like every other primitive future. */
        FreyaValue aux;
        size_t arg_index;
        int primitive;
        if (!freya_vm_has_capability(vm, FREYA_CAP_FILE, span,
                                     "process::command")) {
            for (arg_index = 0; arg_index < argc; arg_index++) {
                freya_value_release(args[arg_index]);
            }
            freya_vm_push(vm, freya_value_void());
            break;
        }
        aux = freya_value_array(argc);
        for (arg_index = 0; arg_index < argc; arg_index++) {
            aux.array->items[arg_index] = args[arg_index];
        }
        primitive =
            id == FREYA_STD_ASYNC_PROCESS_COMMAND
                ? FREYA_PRIM_PROCESS_COMMAND
            : id == FREYA_STD_ASYNC_PROCESS_SPAWN
                ? FREYA_PRIM_PROCESS_SPAWN
            : id == FREYA_STD_ASYNC_PROCESS_SPAWN_PIPED
                ? FREYA_PRIM_PROCESS_SPAWN_PIPED
            : id == FREYA_STD_ASYNC_PROCESS_WAIT
                ? FREYA_PRIM_PROCESS_WAIT
            : id == FREYA_STD_ASYNC_PROCESS_WRITE_STDIN
                ? FREYA_PRIM_PROCESS_WRITE_STDIN
                : FREYA_PRIM_PROCESS_READ_PIPE;
        freya_vm_push(vm, freya_vm_future_primitive(
                              vm, primitive, aux, enum_index));
        break;
    }
    case FREYA_STD_STRING_REVERSE: {
        const char *data = args[0].string->data;
        size_t length = args[0].string->length;
        char *out;
        FreyaValue result = freya_value_string_buffer(length, &out);
        if (freya_utf8_is_ascii(data, length)) {
            size_t at;
            for (at = 0; at < length; at++) {
                out[at] = data[length - 1 - at];
            }
        } else {
            /* Codepoint reverse: walk backwards over
               continuation bytes to each codepoint start. */
            size_t read_at = length;
            size_t write_at = 0;
            while (read_at > 0) {
                size_t start = read_at - 1;
                while (start > 0 &&
                       ((unsigned char)data[start] & 0xC0) == 0x80) {
                    start--;
                }
                memcpy(out + write_at, data + start, read_at - start);
                write_at += read_at - start;
                read_at = start;
            }
        }
        freya_value_release(args[0]);
        freya_vm_push(vm, result);
        break;
    }
    case FREYA_STD_STRING_COUNT: {
        /* Non-overlapping occurrences; empty needle counts 0.
           The search is the shared substring finder, not a
           memcmp at every byte offset. */
        const char *text = args[0].string->data;
        size_t text_length = args[0].string->length;
        const char *needle = args[1].string->data;
        size_t needle_length = args[1].string->length;
        int64_t count = 0;
        size_t from = 0;
        size_t at;
        if (needle_length > 0) {
            while (freya_vm_find_substring(text, text_length, needle,
                                           needle_length, from, &at)) {
                count++;
                from = at + needle_length;
            }
        }
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_vm_push(vm, freya_value_integer(count));
        break;
    }
    case FREYA_STD_FS_GLOB_MATCH: {
        int matched = freya_vm_glob_match(args[0].string->data,
                                    args[0].string->length,
                                    args[1].string->data,
                                    args[1].string->length);
        freya_value_release(args[0]);
        freya_value_release(args[1]);
        freya_vm_push(vm, freya_value_boolean(matched));
        break;
    }
    default:
        freya_vm_runtime_error(vm, span,
            FREYA_DIAG_RUNTIME_INVALID, "invalid std function");
        freya_vm_push(vm, freya_value_void());
        break;
    }
}
