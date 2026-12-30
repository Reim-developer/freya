#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "../test_util.h"

/* Regression: dependencies were vendored into vendor/<name>
   inside every consumer project, so one version per project
   tree, a generated copy to commit or ignore, and no hash
   pinning what was copied. Packages install into the
   FreyaPackages store at <store>/<name>@<version>/ now,
   read-only, with freya.lock pinning version, source, and
   tree hash: two versions coexist in one store, a tampered
   store entry is a hash mismatch at install, no vendor
   directory is created, and an import no deps.frey declares
   is an error even when the store already holds the
   package. */

static int change_dir(const char *path) {
#if defined(_WIN32)
    return _chdir(path) == 0;
#else
    return chdir(path) == 0;
#endif
}

static int path_exists(const char *path) {
#if defined(_WIN32)
    return _access(path, 0) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

static int write_text(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) return 0;
    if (fputs(text, file) == EOF) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int read_text(const char *path, char *buffer,
                     size_t capacity) {
    size_t length;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0;
    length = fread(buffer, 1, capacity - 1, file);
    fclose(file);
    buffer[length] = '\0';
    return 1;
}

static int stream_contains(FILE *stream, const char *needle) {
    char buffer[8192];
    size_t length;
    fflush(stream);
    rewind(stream);
    length = fread(buffer, 1, sizeof buffer - 1, stream);
    buffer[length] = '\0';
    return strstr(buffer, needle) != NULL;
}

static void set_env(const char *name, const char *value) {
#if defined(_WIN32)
    _putenv_s(name, value == NULL ? "" : value);
#else
    if (value == NULL) {
        unsetenv(name);
    } else {
        setenv(name, value, 1);
    }
#endif
}

/* Test-local cleanup walk; never follows a symlink, and
   read-only store directories are made writable first. */
static void remove_tree(const char *path) {
#if defined(_WIN32)
    char pattern[4096];
    WIN32_FIND_DATAA found;
    HANDLE handle;
    DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) return;
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(path);
        return;
    }
    snprintf(pattern, sizeof pattern, "%s/*", path);
    handle = FindFirstFileA(pattern, &found);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            char child[4096];
            if (strcmp(found.cFileName, ".") == 0 ||
                strcmp(found.cFileName, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof child, "%s/%s", path,
                     found.cFileName);
            remove_tree(child);
        } while (FindNextFileA(handle, &found));
        FindClose(handle);
    }
    RemoveDirectoryA(path);
#else
    struct stat info;
    DIR *dir;
    struct dirent *entry;
    if (lstat(path, &info) != 0) return;
    if (!S_ISDIR(info.st_mode)) {
        unlink(path);
        return;
    }
    (void)chmod(path, 0700);
    dir = opendir(path);
    if (dir != NULL) {
        while ((entry = readdir(dir)) != NULL) {
            char child[4096];
            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0) {
                continue;
            }
            snprintf(child, sizeof child, "%s/%s", path,
                     entry->d_name);
            remove_tree(child);
        }
        closedir(dir);
    }
    rmdir(path);
#endif
}

static void make_writable(const char *path) {
#if defined(_WIN32)
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
#else
    chmod(path, 0644);
#endif
}

static void make_readonly(const char *path) {
#if defined(_WIN32)
    SetFileAttributesA(path, FILE_ATTRIBUTE_READONLY);
#else
    chmod(path, 0444);
#endif
}

static const char *BUILD_FILE =
    "FROM std IMPORT build\n"
    "\n"
    "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
    "\tRETURN b.graph(ARRAY app END)\n"
    "END FUNCTION targets\n";

static void write_app_deps(const char *constraint) {
    char text[1024];
    if (constraint == NULL) {
        snprintf(text, sizeof text,
                 "FROM std IMPORT deps\n"
                 "\n"
                 "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
                 "\td.package(\"app\", version: \"0.1.0\")\n"
                 "\tRETURN d.manifest(ARRAY END)\n"
                 "END FUNCTION manifest\n");
    } else {
        snprintf(text, sizeof text,
                 "FROM std IMPORT deps\n"
                 "\n"
                 "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
                 "\td.package(\"app\", version: \"0.1.0\")\n"
                 "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.registry(\"greeter\", \"%s\")\n"
                 "\tRETURN d.manifest(ARRAY greeter END)\n"
                 "END FUNCTION manifest\n",
                 constraint);
    }
    TEST_ASSERT_TRUE(write_text("deps.frey", text));
}

static void make_registry_version(const char *version) {
    char dir[256];
    char path[512];
    char text[1024];
    snprintf(dir, sizeof dir, "registry/greeter/%s", version);
    TEST_ASSERT_TRUE(test_make_dir(dir));
    snprintf(path, sizeof path, "%s/deps.frey", dir);
    snprintf(text, sizeof text,
             "FROM std IMPORT deps\n"
             "\n"
             "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
             "\td.package(\"greeter\", version: \"%s\")\n"
             "\tRETURN d.manifest(ARRAY END)\n"
             "END FUNCTION manifest\n",
             version);
    TEST_ASSERT_TRUE(write_text(path, text));
    snprintf(path, sizeof path, "%s/mod.frey", dir);
    snprintf(text, sizeof text,
             "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
             "\tRETURN \"hello, greeter %s\"\n"
             "END FUNCTION greet\n",
             version);
    TEST_ASSERT_TRUE(write_text(path, text));
}

static int load_main(char *diagnostics, size_t capacity) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    int status;
    diagnostics[0] = '\0';
    freya_diag_init(&diags);
    memset(&program, 0, sizeof program);
    status = freya_load_program(arena, "src/main.frey",
                                &program, &diags);
    if (status != 0 || freya_diag_has_errors(&diags)) {
        FILE *capture = tmpfile();
        if (capture != NULL) {
            size_t length;
            freya_diag_print(&diags, "src/main.frey", capture);
            fflush(capture);
            rewind(capture);
            length = fread(diagnostics, 1, capacity - 1,
                           capture);
            diagnostics[length] = '\0';
            fclose(capture);
        }
        freya_arena_free(arena);
        return status == 0 ? 1 : status;
    }
    freya_arena_free(arena);
    return 0;
}

void test_regression_111_freya_packages_store(void) {
    char root[256];
    char buffer[8192];
    char diagnostics[8192];
    char *install_argv[] = {"freya", "pkg", "install", NULL};
    FILE *out = tmpfile();
    FILE *err = tmpfile();

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
#if defined(_WIN32)
    snprintf(root, sizeof root,
             "freya-regression-packages-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root, "freya-regression-packages-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    TEST_ASSERT_TRUE(change_dir(root));
    TEST_ASSERT_TRUE(test_make_dir("registry"));
    TEST_ASSERT_TRUE(test_make_dir("registry/greeter"));
    make_registry_version("0.1.0");
    make_registry_version("0.2.0");
    TEST_ASSERT_TRUE(test_make_dir("app"));
    TEST_ASSERT_TRUE(change_dir("app"));
    TEST_ASSERT_TRUE(test_make_dir("src"));
    TEST_ASSERT_TRUE(write_text("build.frey", BUILD_FILE));
    TEST_ASSERT_TRUE(write_text(
        "src/main.frey",
        "FROM greeter IMPORT greeter\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(greeter::greet())\n"
        "END FUNCTION main\n"));
    set_env("FREYA_REGISTRY", "../registry");
    set_env("FREYA_PACKAGES", "../store");

    /* Install 0.1.0: store entry, hash-pinned lock, no
       vendor directory, and the loader resolves the
       declared crate from the store. */
    write_app_deps("0.1.0");
    {
        int status = freya_pkg_command(3, install_argv, out,
                                       err);
        if (status != 0) {
            size_t length;
            fflush(err);
            rewind(err);
            length = fread(buffer, 1, sizeof buffer - 1, err);
            buffer[length] = '\0';
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, buffer);
        }
    }
    TEST_ASSERT_TRUE(stream_contains(
        out, "installed greeter 0.1.0 -> "
             "../store/greeter@0.1.0"));
    TEST_ASSERT_TRUE(
        path_exists("../store/greeter@0.1.0/mod.frey"));
    TEST_ASSERT_FALSE(path_exists("vendor"));
    TEST_ASSERT_TRUE(read_text("freya.lock", buffer,
                               sizeof buffer));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "greeter\t0.1.0\tregistry:0.1.0\t"
                       "sha256:"));
    TEST_ASSERT_EQUAL_INT(
        0, load_main(diagnostics, sizeof diagnostics));

    /* A tampered store entry is a hash mismatch at the
       next install, never silently overwritten. */
    make_writable("../store/greeter@0.1.0/mod.frey");
    {
        FILE *file =
            fopen("../store/greeter@0.1.0/mod.frey", "ab");
        TEST_ASSERT_NOT_NULL(file);
        fputs("tampered\n", file);
        fclose(file);
    }
    TEST_ASSERT_NOT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));
    TEST_ASSERT_TRUE(stream_contains(
        err, "hash mismatch for greeter 0.1.0"));
    TEST_ASSERT_TRUE(write_text(
        "../store/greeter@0.1.0/mod.frey",
        "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"hello, greeter 0.1.0\"\n"
        "END FUNCTION greet\n"));
    make_readonly("../store/greeter@0.1.0/mod.frey");
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));

    /* Moving the constraint to 0.2.0 installs beside
       0.1.0: both versions coexist in the store and the
       lock now pins 0.2.0. */
    write_app_deps("0.2.0");
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));
    TEST_ASSERT_TRUE(
        path_exists("../store/greeter@0.1.0/mod.frey"));
    TEST_ASSERT_TRUE(
        path_exists("../store/greeter@0.2.0/mod.frey"));
    TEST_ASSERT_TRUE(read_text("freya.lock", buffer,
                               sizeof buffer));
    TEST_ASSERT_NOT_NULL(
        strstr(buffer, "greeter\t0.2.0\tregistry:0.2.0\t"
                       "sha256:"));
    TEST_ASSERT_EQUAL_INT(
        0, load_main(diagnostics, sizeof diagnostics));

    /* Undeclared: the store holds greeter and the lock
       still names it, but no deps.frey declaration means
       the import is an unknown crate. */
    write_app_deps(NULL);
    TEST_ASSERT_NOT_EQUAL_INT(
        0, load_main(diagnostics, sizeof diagnostics));
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "unknown crate 'greeter'"));

    set_env("FREYA_REGISTRY", NULL);
    set_env("FREYA_PACKAGES", NULL);
    TEST_ASSERT_TRUE(change_dir("../.."));
    remove_tree(root);
    fclose(out);
    fclose(err);
}
