#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif

#include "core/util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "core/alloc.h"

char *freya_join_path(const char *left, const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    int separator = left_length > 0 &&
                    left[left_length - 1] != '/' &&
                    left[left_length - 1] != '\\';
    char *joined = (char *)malloc(left_length +
                                  (size_t)separator +
                                  right_length + 1);
    if (joined == NULL) {
        return NULL;
    }
    memcpy(joined, left, left_length);
    if (separator) {
        joined[left_length] = '/';
    }
    memcpy(joined + left_length + (size_t)separator, right,
           right_length + 1);
    return joined;
}

static char *read_whole(const char *path, size_t *length_out,
                        int fatal_oom) {
    FILE *file = fopen(path, "rb");
    char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    if (file == NULL) {
        return NULL;
    }
    for (;;) {
        size_t got;
        if (length + 8192 + 1 > capacity) {
            size_t grown_capacity =
                capacity == 0 ? 16384 : capacity * 2;
            char *grown =
                (char *)realloc(data, grown_capacity);
            if (grown == NULL) {
                free(data);
                fclose(file);
                if (fatal_oom) {
                    freya_oom();
                }
                return NULL;
            }
            data = grown;
            capacity = grown_capacity;
        }
        got = fread(data + length, 1, 8192, file);
        length += got;
        if (got < 8192) {
            if (ferror(file)) {
                free(data);
                fclose(file);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    data[length] = '\0';
    *length_out = length;
    return data;
}

char *freya_read_whole_file(const char *path,
                            size_t *length_out) {
    return read_whole(path, length_out, 0);
}

char *freya_read_whole_file_fatal_oom(const char *path,
                                      size_t *length_out) {
    return read_whole(path, length_out, 1);
}

int freya_path_exists(const char *path) {
    struct stat info;
    return stat(path, &info) == 0;
}

int freya_file_is_regular(const char *path) {
    struct stat info;
#if defined(_WIN32)
    return stat(path, &info) == 0 &&
           (info.st_mode & _S_IFMT) == _S_IFREG;
#else
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
#endif
}

int freya_file_is_readable(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

char *freya_percent_decode(const char *value, size_t length) {
    char *result = (char *)malloc(length + 1);
    size_t read = 0;
    size_t written = 0;
    if (result == NULL) {
        return NULL;
    }
    while (read < length) {
        if (value[read] == '%' && read + 2 < length) {
            int high = freya_hex_digit_value(value[read + 1]);
            int low = freya_hex_digit_value(value[read + 2]);
            if (high >= 0 && low >= 0 &&
                high * 16 + low != 0) {
                result[written++] = (char)(high * 16 + low);
                read += 3;
                continue;
            }
        }
        result[written++] = value[read++];
    }
    result[written] = '\0';
    return result;
}
