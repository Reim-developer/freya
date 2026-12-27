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

static int path_char_equal(char left, char right) {
    if ((left == '/' || left == '\\') &&
        (right == '/' || right == '\\')) {
        return 1;
    }
#if defined(_WIN32)
    if (left >= 'A' && left <= 'Z') {
        left = (char)(left - 'A' + 'a');
    }
    if (right >= 'A' && right <= 'Z') {
        right = (char)(right - 'A' + 'a');
    }
#endif
    return left == right;
}

static size_t path_trimmed_length(const char *path) {
    size_t length = strlen(path);
    while (length > 1 &&
           (path[length - 1] == '/' || path[length - 1] == '\\')) {
        length--;
    }
    return length;
}

int freya_path_equal(const char *left, const char *right) {
    size_t left_length;
    size_t right_length;
    size_t i;
    if (left == NULL || right == NULL) {
        return left == right;
    }
    left_length = path_trimmed_length(left);
    right_length = path_trimmed_length(right);
    if (left_length != right_length) {
        return 0;
    }
    for (i = 0; i < left_length; i++) {
        if (!path_char_equal(left[i], right[i])) {
            return 0;
        }
    }
    return 1;
}

int freya_path_has_prefix(const char *path, const char *prefix) {
    size_t prefix_length;
    size_t i;
    if (path == NULL || prefix == NULL) {
        return 0;
    }
    prefix_length = path_trimmed_length(prefix);
    if (strlen(path) < prefix_length) {
        return 0;
    }
    for (i = 0; i < prefix_length; i++) {
        if (!path_char_equal(path[i], prefix[i])) {
            return 0;
        }
    }
    return path[prefix_length] == '\0' ||
           path[prefix_length] == '/' ||
           path[prefix_length] == '\\';
}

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

size_t freya_edit_distance_below(const char *a, size_t la,
                                const char *b, size_t limit) {
    size_t lb = strlen(b);
    size_t previous[128];
    size_t current[128];
    size_t i;
    size_t j;
    if (limit == 0 || la > 127 || lb > 127) {
        return limit == 0 ? 1 : limit;
    }
    if ((la > lb ? la - lb : lb - la) >= limit) {
        return limit;
    }
    /* No distance between names this short exceeds 127, so a
       larger limit is exact with the cap clamped to 128; the
       clamp also keeps the band arithmetic below from
       overflowing on a huge limit. */
    if (limit > 128) {
        limit = 128;
    }
    while (la > 0 && lb > 0 && a[0] == b[0]) {
        a++;
        b++;
        la--;
        lb--;
    }
    while (la > 0 && lb > 0 && a[la - 1] == b[lb - 1]) {
        la--;
        lb--;
    }
    if (la == 0) {
        return lb;
    }
    if (lb == 0) {
        return la;
    }
    for (j = 0; j <= lb; j++) {
        previous[j] = j < limit ? j : limit;
    }
    for (i = 1; i <= la; i++) {
        size_t row_min = limit;
        size_t j_first = i + 1 > limit ? i + 1 - limit : 1;
        size_t j_last = i + limit - 1 < lb ? i + limit - 1 : lb;
        current[0] = i < limit ? i : limit;
        if (current[0] < row_min) {
            row_min = current[0];
        }
        for (j = 1; j < j_first; j++) {
            current[j] = limit;
        }
        for (j = j_first; j <= j_last; j++) {
            size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            size_t best = previous[j] + 1;
            if (current[j - 1] + 1 < best) {
                best = current[j - 1] + 1;
            }
            if (previous[j - 1] + cost < best) {
                best = previous[j - 1] + cost;
            }
            if (best > limit) {
                best = limit;
            }
            current[j] = best;
            if (best < row_min) {
                row_min = best;
            }
        }
        for (j = j_last + 1; j <= lb; j++) {
            current[j] = limit;
        }
        if (row_min >= limit) {
            return limit;
        }
        memcpy(previous, current, (lb + 1) * sizeof *previous);
    }
    return previous[lb];
}
