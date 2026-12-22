#define _POSIX_C_SOURCE 200809L
#include "tools/pkg_internal.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#else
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

/* build.frey is a standard requirement: a package without
   one is not a complete Freya project, so package commands
   that resolve or record dependencies refuse it with the
   migration path instead of proceeding half-declared. */
int freya_pkg_require_build_file(FILE *err) {
    if (freya_pkg_file_exists("build.frey")) {
        return 1;
    }
    fprintf(err, "freya pkg: build.frey is required; add one "
                 "declaring the project targets (freya pkg init "
                 "creates it in a new directory)\n");
    return 0;
}

/* deps.frey is the manifest; a freya.toml is the removed
   format and is diagnosed with the migration instead of
   being read. */
int freya_pkg_require_deps_file(FILE *err) {
    if (freya_pkg_file_exists("deps.frey")) {
        return 1;
    }
    if (freya_pkg_file_exists("freya.toml")) {
        fprintf(err, "freya pkg: freya.toml is no longer "
                     "read; declare the package and its "
                     "dependencies in deps.frey through "
                     "std/deps and remove freya.toml\n");
        return 0;
    }
    fprintf(err, "freya pkg: no deps.frey; run freya pkg "
                 "init first\n");
    return 0;
}

int freya_pkg_run_quiet(const char *command) {
    return system(command) == 0;
}

int freya_pkg_copy_tree(const char *from, const char *to) {
    char command[8192];
#if defined(_WIN32)
    snprintf(command, sizeof command,
             "xcopy /E /I /Y /Q \"%s\" \"%s\" >nul", from, to);
#else
    snprintf(command, sizeof command, "cp -R \"%s/.\" \"%s/\"",
             from, to);
#endif
    return freya_pkg_run_quiet(command);
}

void freya_pkg_remove_tree(const char *path) {
    char command[8192];
#if defined(_WIN32)
    snprintf(command, sizeof command, "rmdir /S /Q \"%s\" >nul 2>&1",
             path);
#else
    snprintf(command, sizeof command, "rm -rf \"%s\"", path);
#endif
    (void)freya_pkg_run_quiet(command);
}

