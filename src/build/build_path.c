#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "freya/build_file.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#endif

/* Path helpers shared by the build CLI and the native
   executor host, so separator, drive-letter, and profile
   spelling live in exactly one place. */

char *freya_build_join_path(const char *left,
                            const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    int separator = left_length > 0 &&
                    left[left_length - 1] != '/' &&
                    left[left_length - 1] != '\\';
    char *path = (char *)malloc(left_length + right_length +
                                (separator ? 2 : 1));
    if (path == NULL) return NULL;
    memcpy(path, left, left_length);
    if (separator) path[left_length++] = '/';
    memcpy(path + left_length, right, right_length + 1);
    return path;
}

static int make_one_directory(const char *path) {
#if defined(_WIN32)
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return mkdir(path, 0777) == 0 || errno == EEXIST;
#endif
}

int freya_build_make_directories(const char *path) {
    char *copy;
    char *at;
    int ok = 1;
    if (path == NULL || path[0] == '\0') return 0;
    copy = (char *)malloc(strlen(path) + 1);
    if (copy == NULL) return 0;
    strcpy(copy, path);
    for (at = copy + 1; *at != '\0'; at++) {
        if (*at == '/' || *at == '\\') {
            *at = '\0';
            /* A bare drive letter ("C:") is not a directory
               to create. */
            if (copy[0] != '\0' &&
                !(isalpha((unsigned char)copy[0]) &&
                  copy[1] == ':' && copy[2] == '\0')) {
                if (!make_one_directory(copy)) ok = 0;
            }
            *at = '/';
        }
    }
    if (!make_one_directory(copy)) ok = 0;
    free(copy);
    return ok;
}

int freya_build_make_parent_directories(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    char *parent;
    int ok;
    if (backslash != NULL &&
        (slash == NULL || backslash > slash)) {
        slash = backslash;
    }
    if (slash == NULL) return 1;
    if (slash == path) return 1;
    parent = (char *)malloc((size_t)(slash - path) + 1);
    if (parent == NULL) return 0;
    memcpy(parent, path, (size_t)(slash - path));
    parent[slash - path] = '\0';
    ok = freya_build_make_directories(parent);
    free(parent);
    return ok;
}

const char *freya_build_profile_name(FreyaBuildProfile profile) {
    return profile == FREYA_BUILD_PROFILE_DEBUG ? "debug"
                                                : "release";
}
