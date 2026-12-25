#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#endif

#include "core/fs_tree.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

/* Deep enough for any build or package tree, shallow enough
   that a pathological tree cannot exhaust the stack. */
#define FREYA_REMOVE_TREE_DEPTH_LIMIT 64

static char *join_path(const char *dir, const char *name) {
    size_t dir_length = strlen(dir);
    size_t name_length = strlen(name);
    char *path = malloc(dir_length + name_length + 2);
    if (path == NULL) return NULL;
    memcpy(path, dir, dir_length);
    path[dir_length] = '/';
    memcpy(path + dir_length + 1, name, name_length + 1);
    return path;
}

#if defined(_WIN32)

/* One removal attempt, clearing the read-only attribute
   first: DeleteFile and RemoveDirectory both refuse
   read-only entries. */
static int remove_once(const char *path, int is_directory) {
    DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return GetLastError() == ERROR_FILE_NOT_FOUND ||
               GetLastError() == ERROR_PATH_NOT_FOUND;
    }
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0) {
        SetFileAttributesA(path,
                           attributes & ~FILE_ATTRIBUTE_READONLY);
    }
    return is_directory ? RemoveDirectoryA(path) != 0
                        : DeleteFileA(path) != 0;
}

/* A sharing or lock violation on a file that was just
   written or executed is usually a scanner or a dying
   process holding the handle; it clears in milliseconds,
   but a scanner working through a fresh build tree can
   hold an executable longer. Retry until one deadline
   shared by the whole tree, five seconds out, then report
   the failure honestly instead of spinning or silently
   leaving the tree behind. The deadline must be shared:
   a per-directory attempt budget multiplies across nesting
   levels when a parent rescans a child that is itself
   retrying, turning five seconds into minutes. */
#define FREYA_REMOVE_RETRY_BUDGET_MS 5000
#define FREYA_REMOVE_RETRY_DELAY_MS 50

static int remove_deadline_passed(ULONGLONG deadline) {
    return GetTickCount64() >= deadline;
}

static void remove_retry_sleep(ULONGLONG deadline) {
    ULONGLONG now = GetTickCount64();
    if (now < deadline) {
        ULONGLONG remaining = deadline - now;
        Sleep(remaining < FREYA_REMOVE_RETRY_DELAY_MS
                  ? (DWORD)remaining
                  : FREYA_REMOVE_RETRY_DELAY_MS);
    }
}

static int remove_error_is_transient(DWORD error) {
    return error == ERROR_ACCESS_DENIED ||
           error == ERROR_SHARING_VIOLATION ||
           error == ERROR_LOCK_VIOLATION ||
           error == ERROR_DIR_NOT_EMPTY;
}

static int remove_with_retry(const char *path, int is_directory,
                             ULONGLONG deadline) {
    for (;;) {
        DWORD error;
        if (remove_once(path, is_directory)) return 1;
        error = GetLastError();
        if (!remove_error_is_transient(error) ||
            remove_deadline_passed(deadline)) {
            return 0;
        }
        remove_retry_sleep(deadline);
    }
}

static int remove_tree_at(const char *path, int depth,
                          ULONGLONG deadline) {
    DWORD attributes;
    int ok = 1;
    if (depth > FREYA_REMOVE_TREE_DEPTH_LIMIT) return 0;
    attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return GetLastError() == ERROR_FILE_NOT_FOUND ||
               GetLastError() == ERROR_PATH_NOT_FOUND;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return remove_with_retry(path, 0, deadline);
    }
    /* Removing a child can succeed as a pending delete: the
       entry stays in this directory until the last handle
       closes, so RemoveDirectory reports ERROR_DIR_NOT_EMPTY
       even though every child removal reported success. A
       build daemon can also write a fresh cache entry while
       the tree is being deleted. Rescan and retry the whole
       directory for the same bounded budget instead of
       failing on the first not-empty report; entries that
       vanished in the meantime count as removed. */
    {
        for (;;) {
            char *pattern = join_path(path, "*");
            WIN32_FIND_DATAA found;
            HANDLE handle;
            DWORD error;
            ok = 1;
            if (pattern == NULL) return 0;
            handle = FindFirstFileA(pattern, &found);
            free(pattern);
            if (handle != INVALID_HANDLE_VALUE) {
                do {
                    char *child;
                    if (strcmp(found.cFileName, ".") == 0 ||
                        strcmp(found.cFileName, "..") == 0) {
                        continue;
                    }
                    child = join_path(path, found.cFileName);
                    if (child == NULL ||
                        !remove_tree_at(child, depth + 1,
                                        deadline)) {
                        ok = 0;
                    }
                    free(child);
                } while (FindNextFileA(handle, &found));
                FindClose(handle);
            }
            if (remove_once(path, 1)) return ok;
            error = GetLastError();
            if (!remove_error_is_transient(error) ||
                remove_deadline_passed(deadline)) {
                return 0;
            }
            remove_retry_sleep(deadline);
        }
    }
}

#else

static int remove_tree_at(const char *path, int depth) {
    struct stat info;
    DIR *dir;
    struct dirent *entry;
    int ok = 1;
    if (depth > FREYA_REMOVE_TREE_DEPTH_LIMIT) return 0;
    if (lstat(path, &info) != 0) return 1;
    if (!S_ISDIR(info.st_mode)) return unlink(path) == 0;
    /* A read-only directory refuses child removal; the tree
       is being deleted, so make it writable on the way down. */
    chmod(path, S_IRWXU);
    dir = opendir(path);
    if (dir == NULL) return 0;
    while ((entry = readdir(dir)) != NULL) {
        char *child;
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        child = join_path(path, entry->d_name);
        if (child == NULL || !remove_tree_at(child, depth + 1)) {
            ok = 0;
        }
        free(child);
    }
    closedir(dir);
    return rmdir(path) == 0 && ok;
}

#endif

int freya_remove_tree(const char *path) {
    if (path == NULL || path[0] == '\0') return 0;
#if defined(_WIN32)
    return remove_tree_at(
        path, 0,
        GetTickCount64() + FREYA_REMOVE_RETRY_BUDGET_MS);
#else
    return remove_tree_at(path, 0);
#endif
}
