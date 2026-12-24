#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#include "tools/pkg_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* Filesystem primitives for the package manager: whole-file
   reads and writes, existence checks, the standard-project
   requirements, and directory-tree copy and removal. */

char *freya_pkg_read_file(const char *path) {
    FILE *file = fopen(path, "rb");
    char *buffer;
    size_t length = 0;
    size_t capacity = 8192;
    if (file == NULL) {
        return NULL;
    }
    buffer = (char *)malloc(capacity);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    for (;;) {
        size_t got;
        if (length + 1 >= capacity) {
            capacity *= 2;
            buffer = (char *)realloc(buffer, capacity);
            if (buffer == NULL) {
                fclose(file);
                return NULL;
            }
        }
        got = fread(buffer + length, 1, capacity - length - 1, file);
        length += got;
        if (got == 0) {
            break;
        }
    }
    fclose(file);
    buffer[length] = '\0';
    return buffer;
}

int freya_pkg_write_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return 0;
    }
    if (fputs(text, file) == EOF) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int directory_exists(const char *path) {
    struct stat info;
#if defined(_WIN32)
    return stat(path, &info) == 0 &&
           (info.st_mode & _S_IFDIR) != 0;
#else
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

int freya_pkg_make_dir(const char *path) {
#if defined(_WIN32)
    return _mkdir(path) == 0 || directory_exists(path);
#else
    return mkdir(path, 0777) == 0 || directory_exists(path);
#endif
}

int freya_pkg_file_exists(const char *path) {
    struct stat info;
#if defined(_WIN32)
    return stat(path, &info) == 0 &&
           (info.st_mode & _S_IFMT) == _S_IFREG;
#else
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
#endif
}

int freya_pkg_directory_exists(const char *path) {
    return directory_exists(path);
}

/* A symlink or reparse point at path itself, without
   following it: a git subdir that is a link could install
   a tree outside the clone, so the resolver refuses it
   rather than copying through it. */
int freya_pkg_path_is_link(const char *path) {
#if defined(_WIN32)
    DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
    struct stat info;
    return lstat(path, &info) == 0 && S_ISLNK(info.st_mode);
#endif
}

/* build.frey is a standard requirement: a package without
   one is not a complete Freya project, so package commands
   that resolve or record dependencies refuse it with the
   migration path instead of proceeding half-declared. */
int freya_pkg_require_build_file(FILE *err) {
    if (freya_pkg_file_exists("build.frey")) {
        return 1;
    }
    fprintf(err, "freya pkg: error[E1102]: build.frey is required; add one "
                 "declaring the project targets (freya new "
                 "scaffolds the standard project shape)\n");
    return 0;
}

/* deps.frey is the manifest; a freya.toml is not read. */
int freya_pkg_require_deps_file(FILE *err) {
    if (freya_pkg_file_exists("deps.frey")) {
        return 1;
    }
    if (freya_pkg_file_exists("freya.toml")) {
        fprintf(err, "freya pkg: error[E1105]: freya.toml is not "
                     "read\n");
        return 0;
    }
    fprintf(err, "freya pkg: error[E1104]: no deps.frey; scaffold the "
                 "standard project with freya new first\n");
    return 0;
}

int freya_pkg_run_quiet_argv(char *const argv[]) {
    /* Explicit argv, no shell: a git URL or rev from a
       manifest is one argument however hostile its spelling,
       so command substitution, quote breakouts, and option
       injection through a leading dash have no shell to
       interpret them. Output is discarded; the caller
       reports the failure in its own words. */
    fflush(stdout);
    fflush(stderr);
#if defined(_WIN32)
    {
        int saved_out = _dup(_fileno(stdout));
        int saved_err = _dup(_fileno(stderr));
        int null_fd = _open("NUL", _O_WRONLY);
        intptr_t status;
        if (saved_out < 0 || saved_err < 0 || null_fd < 0) {
            return 0;
        }
        _dup2(null_fd, _fileno(stdout));
        _dup2(null_fd, _fileno(stderr));
        status = _spawnvp(_P_WAIT, argv[0],
                          (const char *const *)argv);
        _dup2(saved_out, _fileno(stdout));
        _dup2(saved_err, _fileno(stderr));
        _close(saved_out);
        _close(saved_err);
        _close(null_fd);
        return status == 0;
    }
#else
    {
        pid_t pid = fork();
        int status;
        if (pid < 0) return 0;
        if (pid == 0) {
            int null_fd = open("/dev/null", O_WRONLY);
            if (null_fd >= 0) {
                dup2(null_fd, STDOUT_FILENO);
                dup2(null_fd, STDERR_FILENO);
                close(null_fd);
            }
            execvp(argv[0], argv);
            _exit(127);
        }
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) return 0;
        }
        return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
#endif
}

/* Directory-tree copy and removal are native walks, never a
   shell command with the path interpolated into it: a path
   is a path, however hostile its spelling (spaces, quotes,
   command substitution, unicode). The walks never follow a
   symlink inside the tree -- a copied symlink stays a
   symlink and a removed symlink is unlinked, so neither
   operation can be redirected outside the tree it names --
   and removal refuses the root and the dot entries outright
   rather than emptying whatever they happen to name. */

#define FREYA_PKG_TREE_DEPTH_LIMIT 256

static char *join_path(const char *left, const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    int separator = left_length > 0 &&
                    left[left_length - 1] != '/' &&
                    left[left_length - 1] != '\\';
    char *joined =
        (char *)malloc(left_length + (size_t)separator +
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

static int removable_path(const char *path) {
    if (path == NULL || path[0] == '\0' ||
        strcmp(path, ".") == 0 || strcmp(path, "..") == 0 ||
        strcmp(path, "/") == 0 || strcmp(path, "\\") == 0) {
        return 0;
    }
#if defined(_WIN32)
    /* A drive root, with or without its separator: "C:",
       "C:/", or "C:\\" alone, never an absolute path
       under a drive. */
    if (path[1] == ':' &&
        (path[2] == '\0' ||
         ((path[2] == '/' || path[2] == '\\') &&
          path[3] == '\0'))) {
        return 0;
    }
#endif
    return 1;
}

/* The canonical spelling of path, malloc-owned, or NULL.
   On POSIX realpath also resolves symlinks; on Windows
   _fullpath normalizes "." and ".." segments. */
static char *canonical_path(const char *path) {
#if defined(_WIN32)
    return _fullpath(NULL, path, 0);
#else
    return realpath(path, NULL);
#endif
}

static int canonical_equal(const char *a, const char *b) {
#if defined(_WIN32)
    return _stricmp(a, b) == 0;
#else
    return strcmp(a, b) == 0;
#endif
}

/* Where `to` sits relative to `from`, comparing canonical
   spellings so "." segments and symlinked parents cannot
   disguise the relation: 0 outside, 1 the same directory,
   2 strictly inside. Both paths must exist; an
   uncanonicalizable path is reported as the same
   directory, which the caller refuses. A destination
   strictly inside the source is the path-dependency-on-
   an-ancestor shape (an example inside libs/hippo
   depending on ../..): the copy skips the destination
   subtree instead of recursing into itself. */
static int copy_relation(const char *from, const char *to,
                         char **canonical_to_out) {
    char *canonical_from = canonical_path(from);
    char *canonical_to = canonical_path(to);
    size_t length;
    int relation;
    *canonical_to_out = NULL;
    if (canonical_from == NULL || canonical_to == NULL) {
        free(canonical_from);
        free(canonical_to);
        return 1;
    }
    if (canonical_equal(canonical_from, canonical_to)) {
        free(canonical_from);
        free(canonical_to);
        return 1;
    }
    length = strlen(canonical_from);
#if defined(_WIN32)
    relation = _strnicmp(canonical_from, canonical_to,
                         length) == 0 &&
                       (canonical_to[length] == '/' ||
                        canonical_to[length] == '\\')
                   ? 2
                   : 0;
#else
    relation = strncmp(canonical_from, canonical_to,
                       length) == 0 &&
                       canonical_to[length] == '/'
                   ? 2
                   : 0;
#endif
    free(canonical_from);
    if (relation == 2) {
        *canonical_to_out = canonical_to;
    } else {
        free(canonical_to);
    }
    return relation;
}

/* True when child_from is the destination subtree the
   copy must skip (see copy_relation). */
static int is_skipped_subtree(const char *child_from,
                              const char *skip) {
    char *canonical_child;
    int skipped;
    if (skip == NULL) return 0;
    canonical_child = canonical_path(child_from);
    if (canonical_child == NULL) return 0;
    skipped = canonical_equal(canonical_child, skip);
    free(canonical_child);
    return skipped;
}

#if defined(_WIN32)

static int copy_entry(const char *from, const char *to,
                      int depth, const char *skip) {
    DWORD attributes = GetFileAttributesA(from);
    DWORD existing;
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        depth > FREYA_PKG_TREE_DEPTH_LIMIT) {
        return 0;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        char *pattern;
        WIN32_FIND_DATAA found;
        HANDLE handle;
        int ok = 1;
        existing = GetFileAttributesA(to);
        if (existing != INVALID_FILE_ATTRIBUTES &&
            ((existing & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
             (existing & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
            SetFileAttributesA(to, FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileA(to)) {
                return 0;
            }
            existing = INVALID_FILE_ATTRIBUTES;
        }
        if (existing == INVALID_FILE_ATTRIBUTES &&
            !CreateDirectoryA(to, NULL)) {
            return 0;
        }
        pattern = join_path(from, "*");
        if (pattern == NULL) {
            return 0;
        }
        handle = FindFirstFileA(pattern, &found);
        free(pattern);
        if (handle == INVALID_HANDLE_VALUE) {
            /* An empty directory has no first entry. */
            return GetLastError() == ERROR_FILE_NOT_FOUND;
        }
        do {
            char *child_from;
            char *child_to;
            if (strcmp(found.cFileName, ".") == 0 ||
                strcmp(found.cFileName, "..") == 0) {
                continue;
            }
            child_from = join_path(from, found.cFileName);
            child_to = join_path(to, found.cFileName);
            if (child_from == NULL || child_to == NULL ||
                (!is_skipped_subtree(child_from, skip) &&
                 !copy_entry(child_from, child_to, depth + 1,
                             skip))) {
                ok = 0;
            }
            free(child_from);
            free(child_to);
        } while (FindNextFileA(handle, &found));
        FindClose(handle);
        return ok;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        /* A directory reparse point (junction or symlink):
           copying through it would install a tree outside the
           package, so it is refused rather than followed. */
        return 0;
    }
    existing = GetFileAttributesA(to);
    if (existing != INVALID_FILE_ATTRIBUTES) {
        if ((existing & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
            (existing & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
            return 0;
        }
        SetFileAttributesA(to, FILE_ATTRIBUTE_NORMAL);
    }
    return CopyFileA(from, to, FALSE) != 0;
}

static int remove_entry(const char *path, int depth) {
    DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return GetLastError() == ERROR_FILE_NOT_FOUND ||
               GetLastError() == ERROR_PATH_NOT_FOUND;
    }
    if (depth > FREYA_PKG_TREE_DEPTH_LIMIT) {
        return 0;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileA(path) != 0;
    }
    {
        char *pattern = join_path(path, "*");
        WIN32_FIND_DATAA found;
        HANDLE handle;
        int ok = 1;
        if (pattern == NULL) {
            return 0;
        }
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
                    !remove_entry(child, depth + 1)) {
                    ok = 0;
                }
                free(child);
            } while (FindNextFileA(handle, &found));
            FindClose(handle);
        }
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        return RemoveDirectoryA(path) != 0 && ok;
    }
}

#else

static int copy_file_bytes(const char *from, const char *to,
                           mode_t mode) {
    FILE *source = fopen(from, "rb");
    FILE *target;
    char buffer[65536];
    size_t got;
    int ok = 1;
    if (source == NULL) {
        return 0;
    }
    target = fopen(to, "wb");
    if (target == NULL) {
        fclose(source);
        return 0;
    }
    while ((got = fread(buffer, 1, sizeof buffer, source)) > 0) {
        if (fwrite(buffer, 1, got, target) != got) {
            ok = 0;
            break;
        }
    }
    if (ferror(source)) {
        ok = 0;
    }
    fclose(source);
    if (fclose(target) != 0) {
        ok = 0;
    }
    /* The permission bits travel with the copy (an installed
       executable stays executable); setuid and setgid do
       not. */
    if (ok && chmod(to, mode & 0777) != 0) {
        ok = 0;
    }
    return ok;
}

static int copy_entry(const char *from, const char *to,
                      int depth, const char *skip) {
    struct stat info;
    struct stat existing;
    if (depth > FREYA_PKG_TREE_DEPTH_LIMIT ||
        lstat(from, &info) != 0) {
        return 0;
    }
    if (S_ISDIR(info.st_mode)) {
        DIR *dir;
        struct dirent *entry;
        int ok = 1;
        if (lstat(to, &existing) == 0) {
            if (!S_ISDIR(existing.st_mode)) {
                if (unlink(to) != 0 || mkdir(to, 0777) != 0) {
                    return 0;
                }
            }
        } else if (mkdir(to, 0777) != 0) {
            return 0;
        }
        dir = opendir(from);
        if (dir == NULL) {
            return 0;
        }
        while ((entry = readdir(dir)) != NULL) {
            char *child_from;
            char *child_to;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            child_from = join_path(from, entry->d_name);
            child_to = join_path(to, entry->d_name);
            if (child_from == NULL || child_to == NULL ||
                (!is_skipped_subtree(child_from, skip) &&
                 !copy_entry(child_from, child_to, depth + 1,
                             skip))) {
                ok = 0;
            }
            free(child_from);
            free(child_to);
        }
        closedir(dir);
        /* The directory mode is applied last, so a read-only
           source directory does not block its own children. */
        if (chmod(to, (info.st_mode & 0777) | 0200) != 0) {
            ok = 0;
        }
        return ok;
    }
    if (lstat(to, &existing) == 0) {
        if (S_ISDIR(existing.st_mode)) {
            return 0;
        }
        /* Never write through a destination symlink or other
           non-regular entry: it is replaced, not followed. */
        if (!S_ISREG(existing.st_mode) && unlink(to) != 0) {
            return 0;
        }
        if (S_ISREG(existing.st_mode)) {
            (void)chmod(to, 0600);
        }
    }
    if (S_ISLNK(info.st_mode)) {
        char *target =
            (char *)malloc((size_t)info.st_size + 2);
        ssize_t length;
        int ok;
        if (target == NULL) {
            return 0;
        }
        length = readlink(from, target,
                          (size_t)info.st_size + 1);
        if (length < 0) {
            free(target);
            return 0;
        }
        target[length] = '\0';
        if (lstat(to, &existing) == 0 && unlink(to) != 0) {
            free(target);
            return 0;
        }
        ok = symlink(target, to) == 0;
        free(target);
        return ok;
    }
    if (!S_ISREG(info.st_mode)) {
        /* Devices, FIFOs, and sockets have no package
           meaning and opening one could block forever. */
        return 0;
    }
    return copy_file_bytes(from, to, info.st_mode);
}

static int remove_entry(const char *path, int depth) {
    struct stat info;
    if (lstat(path, &info) != 0) {
        return errno == ENOENT || errno == ENOTDIR;
    }
    if (depth > FREYA_PKG_TREE_DEPTH_LIMIT) {
        return 0;
    }
    if (!S_ISDIR(info.st_mode)) {
        return unlink(path) == 0;
    }
    {
        DIR *dir;
        struct dirent *entry;
        int ok = 1;
        /* A read-only directory in the tree being removed
           must not block removing its children. */
        (void)chmod(path, 0700);
        dir = opendir(path);
        if (dir == NULL) {
            return 0;
        }
        while ((entry = readdir(dir)) != NULL) {
            char *child;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            child = join_path(path, entry->d_name);
            if (child == NULL ||
                !remove_entry(child, depth + 1)) {
                ok = 0;
            }
            free(child);
        }
        closedir(dir);
        return rmdir(path) == 0 && ok;
    }
}

#endif

/* Copies the contents of directory `from` into directory
   `to`, creating `to` when missing. Returns 0 on any
   failure; a partial copy may remain, as with cp. */
int freya_pkg_copy_tree(const char *from, const char *to) {
    struct stat info;
    if (!removable_path(from) || !removable_path(to) ||
        stat(from, &info) != 0) {
        return 0;
    }
#if defined(_WIN32)
    if ((info.st_mode & _S_IFDIR) == 0) {
        return 0;
    }
#else
    if (!S_ISDIR(info.st_mode)) {
        return 0;
    }
    {
        struct stat existing;
        /* A destination symlink is refused, not written
           through; the caller stages into a fresh
           directory it owns. */
        if (lstat(to, &existing) == 0 &&
            S_ISLNK(existing.st_mode)) {
            return 0;
        }
    }
#endif
    if (!freya_pkg_make_dir(to)) {
        return 0;
    }
    {
        char *skip = NULL;
        int relation = copy_relation(from, to, &skip);
        int ok;
        if (relation == 1) {
            return 0;
        }
#if defined(_WIN32)
        ok = copy_entry(from, to, 0, skip);
#else
        {
            /* The named source may itself be a symlink to
               a directory; only links inside the tree are
               copied as links. */
            char *resolved = realpath(from, NULL);
            if (resolved == NULL) {
                free(skip);
                return 0;
            }
            ok = copy_entry(resolved, to, 0, skip);
            free(resolved);
        }
#endif
        free(skip);
        return ok;
    }
}

/* Removes a file, symlink, or directory tree. A missing
   path is already removed. Returns 0 when anything could
   not be removed, so a stale tree is never silently
   installed over. Read-only store entries are made
   writable again on the way down. */
int freya_pkg_remove_tree(const char *path) {
    if (!removable_path(path)) {
        return 0;
    }
    return remove_entry(path, 0);
}

int freya_pkg_make_dirs(const char *path) {
    char buffer[4096];
    size_t length = strlen(path);
    size_t i;
    if (length == 0 || length >= sizeof buffer) {
        return 0;
    }
    memcpy(buffer, path, length + 1);
    for (i = 1; i <= length; i++) {
        if (buffer[i] == '/' || buffer[i] == '\\' ||
            buffer[i] == '\0') {
            char saved = buffer[i];
            buffer[i] = '\0';
            if (buffer[0] != '\0' &&
                strcmp(buffer, ".") != 0 &&
                !(buffer[1] == ':' && buffer[2] == '\0') &&
                !freya_pkg_make_dir(buffer)) {
                return 0;
            }
            buffer[i] = saved;
            if (saved == '\0') {
                break;
            }
        }
    }
    return directory_exists(path);
}

#if defined(_WIN32)

static int readonly_entry(const char *path, int depth) {
    DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        depth > FREYA_PKG_TREE_DEPTH_LIMIT) {
        return 0;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return SetFileAttributesA(
                   path, attributes | FILE_ATTRIBUTE_READONLY) != 0;
    }
    {
        char *pattern = join_path(path, "*");
        WIN32_FIND_DATAA found;
        HANDLE handle;
        int ok = 1;
        if (pattern == NULL) {
            return 0;
        }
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
                    !readonly_entry(child, depth + 1)) {
                    ok = 0;
                }
                free(child);
            } while (FindNextFileA(handle, &found));
            FindClose(handle);
        }
        return ok;
    }
}

#else

static int readonly_entry(const char *path, int depth) {
    struct stat info;
    if (depth > FREYA_PKG_TREE_DEPTH_LIMIT ||
        lstat(path, &info) != 0) {
        return 0;
    }
    if (S_ISLNK(info.st_mode)) {
        return 1;
    }
    if (S_ISDIR(info.st_mode)) {
        DIR *dir = opendir(path);
        struct dirent *entry;
        int ok = 1;
        if (dir == NULL) {
            return 0;
        }
        while ((entry = readdir(dir)) != NULL) {
            char *child;
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            child = join_path(path, entry->d_name);
            if (child == NULL ||
                !readonly_entry(child, depth + 1)) {
                ok = 0;
            }
            free(child);
        }
        closedir(dir);
        /* The directory goes read-only last, after its
           children: 0555 keeps it listable and traversable
           but not writable. */
        if (chmod(path, 0555) != 0) {
            ok = 0;
        }
        return ok;
    }
    if (!S_ISREG(info.st_mode)) {
        return 0;
    }
    return chmod(path, (info.st_mode & 0111) != 0 ? 0555
                                                  : 0444) == 0;
}

#endif

int freya_pkg_make_readonly_tree(const char *path) {
    if (!removable_path(path)) {
        return 0;
    }
    return readonly_entry(path, 0);
}

int freya_pkg_rename_path(const char *from, const char *to) {
    if (!removable_path(from) || !removable_path(to)) {
        return 0;
    }
    return rename(from, to) == 0;
}
