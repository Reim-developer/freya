#define _POSIX_C_SOURCE 200809L

#include "vm/internal.h"

#include "core/utf8.h"
#include "vm/platform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
    default:
        freya_vm_runtime_error(vm, span, "invalid std function");
        freya_vm_push(vm, freya_value_void());
        break;
    }
}
