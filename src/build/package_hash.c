#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#include "freya/package_store.h"

#include "freya/cpp_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

/* Canonical package tree hash: every entry under the
   package directory contributes one manifest line, sorted
   by relative path, and the hash is SHA-256 of the
   manifest. A file line carries its length, executable
   bit, and content hash, so renaming, editing, or
   chmod +x all change the package hash; a symlink line
   carries its target and is never followed. The top-level
   .git directory and freya.lock are excluded (clone
   metadata and generated consumer state). */

#define HASH_DEPTH_LIMIT 256

typedef struct {
    char *line;
    char *relative;
} HashEntry;

typedef struct {
    HashEntry *entries;
    size_t count;
    size_t capacity;
    int failed;
} HashWalk;

static char *join_path(const char *left, const char *right) {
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

static char *copy_string(const char *text) {
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy != NULL) {
        memcpy(copy, text, length + 1);
    }
    return copy;
}

static void add_entry(HashWalk *walk, const char *relative,
                      char *line) {
    HashEntry *grown;
    if (line == NULL || walk->failed) {
        free(line);
        walk->failed = 1;
        return;
    }
    if (walk->count == walk->capacity) {
        size_t next =
            walk->capacity == 0 ? 64 : walk->capacity * 2;
        grown = (HashEntry *)realloc(walk->entries,
                                     next * sizeof *grown);
        if (grown == NULL) {
            free(line);
            walk->failed = 1;
            return;
        }
        walk->entries = grown;
        walk->capacity = next;
    }
    walk->entries[walk->count].relative =
        copy_string(relative);
    if (walk->entries[walk->count].relative == NULL) {
        free(line);
        walk->failed = 1;
        return;
    }
    walk->entries[walk->count].line = line;
    walk->count++;
}

static char *format_line(const char *kind, const char *detail,
                         const char *relative) {
    size_t length = strlen(kind) + strlen(detail) +
                    strlen(relative) + 4;
    char *line = (char *)malloc(length);
    if (line != NULL) {
        snprintf(line, length, "%s %s %s\n", kind, detail,
                 relative);
    }
    return line;
}

static int hash_file(const char *path, char hex[65],
                     unsigned long long *length_out) {
    FILE *file = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t length = 0;
    size_t capacity = 0;
    if (file == NULL) {
        return 0;
    }
    for (;;) {
        size_t got;
        if (length == capacity) {
            size_t next = capacity == 0 ? 65536 : capacity * 2;
            unsigned char *grown =
                (unsigned char *)realloc(data, next);
            if (grown == NULL) {
                free(data);
                fclose(file);
                return 0;
            }
            data = grown;
            capacity = next;
        }
        got = fread(data + length, 1, capacity - length, file);
        length += got;
        if (got == 0) {
            break;
        }
    }
    if (ferror(file)) {
        free(data);
        fclose(file);
        return 0;
    }
    fclose(file);
    freya_crypto_sha256_hex(data, length, hex);
    free(data);
    *length_out = (unsigned long long)length;
    return 1;
}

static void add_file(HashWalk *walk, const char *path,
                     const char *relative, int executable) {
    char hex[65];
    char detail[128];
    unsigned long long length = 0;
    if (!hash_file(path, hex, &length)) {
        walk->failed = 1;
        return;
    }
    snprintf(detail, sizeof detail, "%d %llu %s", executable,
             length, hex);
    add_entry(walk, relative,
              format_line("F", detail, relative));
}

static int excluded_top(const char *relative) {
    return strcmp(relative, ".git") == 0 ||
           strcmp(relative, "freya.lock") == 0;
}

#if defined(_WIN32)

static void walk_dir(HashWalk *walk, const char *dir,
                     const char *relative, int depth) {
    char *pattern;
    WIN32_FIND_DATAA found;
    HANDLE handle;
    if (walk->failed || depth > HASH_DEPTH_LIMIT) {
        walk->failed = 1;
        return;
    }
    pattern = join_path(dir, "*");
    if (pattern == NULL) {
        walk->failed = 1;
        return;
    }
    handle = FindFirstFileA(pattern, &found);
    free(pattern);
    if (handle == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) {
            walk->failed = 1;
        }
        return;
    }
    do {
        char *child_path;
        char *child_relative;
        if (strcmp(found.cFileName, ".") == 0 ||
            strcmp(found.cFileName, "..") == 0) {
            continue;
        }
        child_path = join_path(dir, found.cFileName);
        child_relative = relative[0] == '\0'
                             ? copy_string(found.cFileName)
                             : join_path(relative,
                                         found.cFileName);
        if (child_path == NULL || child_relative == NULL) {
            walk->failed = 1;
        } else if (relative[0] == '\0' &&
                   excluded_top(child_relative)) {
            /* Clone metadata / generated lock: not content. */
        } else if ((found.dwFileAttributes &
                    FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if ((found.dwFileAttributes &
                 FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                walk->failed = 1;
            } else {
                add_entry(walk, child_relative,
                          format_line("D", "-", child_relative));
                walk_dir(walk, child_path, child_relative,
                         depth + 1);
            }
        } else {
            add_file(walk, child_path, child_relative, 0);
        }
        free(child_path);
        free(child_relative);
    } while (!walk->failed && FindNextFileA(handle, &found));
    FindClose(handle);
}

#else

static void walk_dir(HashWalk *walk, const char *dir,
                     const char *relative, int depth) {
    DIR *handle;
    struct dirent *entry;
    if (walk->failed || depth > HASH_DEPTH_LIMIT) {
        walk->failed = 1;
        return;
    }
    handle = opendir(dir);
    if (handle == NULL) {
        walk->failed = 1;
        return;
    }
    while (!walk->failed && (entry = readdir(handle)) != NULL) {
        char *child_path;
        char *child_relative;
        struct stat info;
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        child_path = join_path(dir, entry->d_name);
        child_relative = relative[0] == '\0'
                             ? copy_string(entry->d_name)
                             : join_path(relative, entry->d_name);
        if (child_path == NULL || child_relative == NULL ||
            lstat(child_path, &info) != 0) {
            walk->failed = 1;
        } else if (relative[0] == '\0' &&
                   excluded_top(child_relative)) {
            /* Clone metadata / generated lock: not content. */
        } else if (S_ISDIR(info.st_mode)) {
            add_entry(walk, child_relative,
                      format_line("D", "-", child_relative));
            walk_dir(walk, child_path, child_relative,
                     depth + 1);
        } else if (S_ISLNK(info.st_mode)) {
            char *target =
                (char *)malloc((size_t)info.st_size + 2);
            ssize_t length =
                target == NULL
                    ? -1
                    : readlink(child_path, target,
                               (size_t)info.st_size + 1);
            if (length < 0) {
                walk->failed = 1;
            } else {
                target[length] = '\0';
                add_entry(walk, child_relative,
                          format_line("L", target,
                                      child_relative));
            }
            free(target);
        } else if (S_ISREG(info.st_mode)) {
            add_file(walk, child_path, child_relative,
                     (info.st_mode & 0111) != 0);
        } else {
            walk->failed = 1;
        }
        free(child_path);
        free(child_relative);
    }
    closedir(handle);
}

#endif

static int compare_entries(const void *left, const void *right) {
    const HashEntry *a = (const HashEntry *)left;
    const HashEntry *b = (const HashEntry *)right;
    return strcmp(a->relative, b->relative);
}

int freya_package_tree_hash(const char *dir, char out[65]) {
    HashWalk walk;
    char *manifest = NULL;
    size_t length = 0;
    size_t capacity = 0;
    size_t i;
    int ok;
    memset(&walk, 0, sizeof walk);
    walk_dir(&walk, dir, "", 0);
    ok = !walk.failed;
    if (ok && walk.count > 1) {
        qsort(walk.entries, walk.count, sizeof *walk.entries,
              compare_entries);
    }
    for (i = 0; ok && i < walk.count; i++) {
        size_t line_length = strlen(walk.entries[i].line);
        if (length + line_length + 1 > capacity) {
            size_t next = capacity == 0 ? 8192 : capacity;
            char *grown;
            while (next < length + line_length + 1) {
                next *= 2;
            }
            grown = (char *)realloc(manifest, next);
            if (grown == NULL) {
                ok = 0;
                break;
            }
            manifest = grown;
            capacity = next;
        }
        memcpy(manifest + length, walk.entries[i].line,
               line_length);
        length += line_length;
        manifest[length] = '\0';
    }
    if (ok) {
        freya_crypto_sha256_hex(
            (const unsigned char *)(manifest == NULL ? ""
                                                     : manifest),
            length, out);
    }
    free(manifest);
    for (i = 0; i < walk.count; i++) {
        free(walk.entries[i].line);
        free(walk.entries[i].relative);
    }
    free(walk.entries);
    return ok;
}
