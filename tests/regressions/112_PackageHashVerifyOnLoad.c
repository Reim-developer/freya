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
#include "freya/checker.h"
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "freya/tools.h"
#include "freya/vm.h"
#include "../test_util.h"

/* Regression: install and the declared-graph build verified
   a FreyaPackages store entry against the freya.lock hash,
   but the loader did not, so tampering with the store and
   running the program directly (freya run) executed the
   tampered package code. The loader now verifies the whole
   store tree against the lock hash before loading any file
   from it: a mismatch is a hard error naming the package
   and the expected and actual hashes, and no package code
   runs. The tampered greet() below returns a different
   marker, so on the unfixed loader this test observes the
   tampered marker in the program output. */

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

static void make_dir_writable(const char *path) {
#if defined(_WIN32)
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
#else
    chmod(path, 0700);
#endif
}

static void make_readonly(const char *path) {
#if defined(_WIN32)
    SetFileAttributesA(path, FILE_ATTRIBUTE_READONLY);
#else
    chmod(path, 0444);
#endif
}

static const char *GREETER_SOURCE =
    "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"PACKAGE-RAN\"\n"
    "END FUNCTION greet\n";

static const char *GREETER_TAMPERED =
    "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"TAMPERED-RAN\"\n"
    "END FUNCTION greet\n";

/* Loads, checks, compiles, and runs src/main.frey the way
   freya run does, capturing program output and diagnostics
   separately. Returns 0 only when the program ran. */
static int run_main(char *output, size_t output_capacity,
                    char *diagnostics,
                    size_t diagnostics_capacity) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    int status;
    output[0] = '\0';
    diagnostics[0] = '\0';
    freya_diag_init(&diags);
    memset(&program, 0, sizeof program);
    status = freya_load_program(arena, "src/main.frey",
                                &program, &diags);
    if (status == 0 && !freya_diag_has_errors(&diags)) {
        freya_check(arena, &program, &diags);
    }
    if (status == 0 && !freya_diag_has_errors(&diags)) {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled != NULL &&
            !freya_diag_has_errors(&diags)) {
            FILE *capture = tmpfile();
            if (capture != NULL) {
                size_t length;
                status = freya_vm_run(arena, compiled, &diags,
                                      capture);
                fflush(capture);
                rewind(capture);
                length = fread(output, 1, output_capacity - 1,
                               capture);
                output[length] = '\0';
                fclose(capture);
            } else {
                status = 1;
            }
        } else {
            status = 1;
        }
        if (compiled != NULL) {
            freya_compiled_program_free(compiled);
        }
    } else if (status == 0) {
        status = 1;
    }
    if (freya_diag_has_errors(&diags)) {
        FILE *capture = tmpfile();
        if (capture != NULL) {
            size_t length;
            freya_diag_print(&diags, "src/main.frey", capture);
            fflush(capture);
            rewind(capture);
            length = fread(diagnostics, 1,
                           diagnostics_capacity - 1, capture);
            diagnostics[length] = '\0';
            fclose(capture);
        }
        if (status == 0) {
            status = 1;
        }
    }
    freya_arena_free(arena);
    return status;
}

void test_regression_112_package_hash_verify_on_load(void) {
    char root[256];
    char buffer[8192];
    char output[8192];
    char diagnostics[8192];
    char pinned[80];
    char *install_argv[] = {"freya", "pkg", "install", NULL};
    FILE *out = tmpfile();
    FILE *err = tmpfile();

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
#if defined(_WIN32)
    snprintf(root, sizeof root,
             "freya-regression-hash-verify-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root,
             "freya-regression-hash-verify-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    TEST_ASSERT_TRUE(change_dir(root));
    TEST_ASSERT_TRUE(test_make_dir("registry"));
    TEST_ASSERT_TRUE(test_make_dir("registry/greeter"));
    TEST_ASSERT_TRUE(test_make_dir("registry/greeter/0.1.0"));
    TEST_ASSERT_TRUE(write_text(
        "registry/greeter/0.1.0/deps.frey",
        "FROM std IMPORT deps\n"
        "\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"greeter\", version: \"0.1.0\")\n"
        "\tRETURN d.manifest(ARRAY END)\n"
        "END FUNCTION manifest\n"));
    TEST_ASSERT_TRUE(write_text("registry/greeter/0.1.0/mod.frey",
                                GREETER_SOURCE));
    TEST_ASSERT_TRUE(test_make_dir("app"));
    TEST_ASSERT_TRUE(change_dir("app"));
    TEST_ASSERT_TRUE(test_make_dir("src"));
    TEST_ASSERT_TRUE(write_text(
        "build.frey",
        "FROM std IMPORT build\n"
        "\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n"));
    TEST_ASSERT_TRUE(write_text(
        "deps.frey",
        "FROM std IMPORT deps\n"
        "\n"
        "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
        "\td.package(\"app\", version: \"0.1.0\")\n"
        "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.registry(\"greeter\", \"0.1.0\")\n"
        "\tRETURN d.manifest(ARRAY greeter END)\n"
        "END FUNCTION manifest\n"));
    TEST_ASSERT_TRUE(write_text(
        "src/main.frey",
        "FROM greeter IMPORT greeter\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(greeter::greet())\n"
        "END FUNCTION main\n"));
    set_env("FREYA_REGISTRY", "../registry");
    set_env("FREYA_PACKAGES", "../store");
    TEST_ASSERT_EQUAL_INT(
        0, freya_pkg_command(3, install_argv, out, err));
    TEST_ASSERT_TRUE(
        path_exists("../store/greeter@0.1.0/mod.frey"));
    TEST_ASSERT_TRUE(read_text("freya.lock", buffer,
                               sizeof buffer));
    {
        const char *hash = strstr(buffer, "sha256:");
        TEST_ASSERT_NOT_NULL(hash);
        TEST_ASSERT_TRUE(strlen(hash) >= 71);
        memcpy(pinned, hash, 71);
        pinned[71] = '\0';
    }

    /* Untampered: the package loads and runs. */
    TEST_ASSERT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NOT_NULL(strstr(output, "PACKAGE-RAN"));

    /* Tampered store file: the load is a hard hash-mismatch
       error naming the package and both hashes, and the
       tampered code never runs. */
    make_writable("../store/greeter@0.1.0/mod.frey");
    TEST_ASSERT_TRUE(write_text("../store/greeter@0.1.0/mod.frey",
                                GREETER_TAMPERED));
    TEST_ASSERT_NOT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NULL(strstr(output, "TAMPERED-RAN"));
    TEST_ASSERT_NULL(strstr(output, "PACKAGE-RAN"));
    TEST_ASSERT_NOT_NULL(strstr(
        diagnostics, "hash mismatch for greeter 0.1.0"));
    TEST_ASSERT_NOT_NULL(strstr(diagnostics, pinned));
    TEST_ASSERT_NOT_NULL(
        strstr(diagnostics, "hashes to sha256:"));

    /* Restored: the same load runs again, so the failure
       above is the tampering, not a broken fixture. */
    TEST_ASSERT_TRUE(write_text("../store/greeter@0.1.0/mod.frey",
                                GREETER_SOURCE));
    make_readonly("../store/greeter@0.1.0/mod.frey");
    TEST_ASSERT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NOT_NULL(strstr(output, "PACKAGE-RAN"));

    /* A file no import names is still package content: an
       extra file in the store tree is the same mismatch,
       because the lock pins the whole tree hash. */
    make_dir_writable("../store/greeter@0.1.0");
    TEST_ASSERT_TRUE(write_text(
        "../store/greeter@0.1.0/extra.txt", "tampered\n"));
    TEST_ASSERT_NOT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NULL(strstr(output, "PACKAGE-RAN"));
    TEST_ASSERT_NOT_NULL(strstr(
        diagnostics, "hash mismatch for greeter 0.1.0"));
    remove_tree("../store/greeter@0.1.0/extra.txt");
    TEST_ASSERT_EQUAL_INT(
        0, run_main(output, sizeof output, diagnostics,
                    sizeof diagnostics));
    TEST_ASSERT_NOT_NULL(strstr(output, "PACKAGE-RAN"));

    set_env("FREYA_REGISTRY", NULL);
    set_env("FREYA_PACKAGES", NULL);
    TEST_ASSERT_TRUE(change_dir("../.."));
    remove_tree(root);
    fclose(out);
    fclose(err);
}
