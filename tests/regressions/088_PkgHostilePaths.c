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
#include <limits.h>
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/tools.h"
#include "../test_util.h"

/* Regression: installing copied and removed directory trees
   by interpolating paths into a shell command (cp -R /
   rm -rf, xcopy / rmdir), so a package path containing a
   quote, a command substitution, or other shell syntax was
   executed or broke the copy instead of naming a directory.
   Copying and removal are native filesystem walks now: a
   path is a path, however hostile its spelling, and
   symlinks are never followed into a tree being copied or
   removed. The hostile package here is a transitive path
   dependency, so install copies it into the FreyaPackages
   store; a stale vendor directory in the project is not
   touched at all, and a store entry replaced by a symlink
   to an outside tree is refused, never emptied. */

/* The dependency directory name: spaces, quotes, command
   substitution, backticks, a separator, and unicode on
   POSIX; the subset Windows filenames allow there. */
#if defined(_WIN32)
#define HOSTILE_DIR "greeter dir & echo pwned & %PATH% ; dépôt-日本語"
#else
#define HOSTILE_DIR                                                   \
    "greeter dir\";touch pwned;echo \" '$(touch pwned2)' "             \
    "`touch pwned3` & dépôt-日本語"
#endif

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
    if (file == NULL) {
        return 0;
    }
    if (fputs(text, file) == EOF) {
        fclose(file);
        return 0;
    }
    return fclose(file) == 0;
}

static int read_equals(const char *path, const char *expected) {
    char buffer[4096];
    size_t length;
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    length = fread(buffer, 1, sizeof buffer - 1, file);
    fclose(file);
    buffer[length] = '\0';
    return strcmp(buffer, expected) == 0;
}

/* Joins with a separator, or fails with an empty out when
   the joined path does not fit: a truncated path would
   name a different file than the test built, so callers
   assert on the result instead of acting on a prefix. */
static int join(char *out, size_t capacity, const char *left,
                const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    if (left_length + 1 + right_length + 1 > capacity) {
        out[0] = '\0';
        return 0;
    }
    memcpy(out, left, left_length);
    out[left_length] = '/';
    memcpy(out + left_length + 1, right, right_length + 1);
    return 1;
}

/* Test-local cleanup walk; never follows a symlink. */
static void remove_tree(const char *path) {
#if defined(_WIN32)
    char pattern[4096];
    WIN32_FIND_DATAA found;
    HANDLE handle;
    DWORD attributes = GetFileAttributesA(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(path);
        return;
    }
    if (!join(pattern, sizeof pattern, path, "*")) {
        return;
    }
    handle = FindFirstFileA(pattern, &found);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            char child[4096];
            if (strcmp(found.cFileName, ".") == 0 ||
                strcmp(found.cFileName, "..") == 0) {
                continue;
            }
            if (join(child, sizeof child, path,
                     found.cFileName)) {
                remove_tree(child);
            }
        } while (FindNextFileA(handle, &found));
        FindClose(handle);
    }
    RemoveDirectoryA(path);
#else
    struct stat info;
    if (lstat(path, &info) != 0) {
        return;
    }
    if (!S_ISDIR(info.st_mode)) {
        unlink(path);
        return;
    }
    {
        DIR *dir;
        (void)chmod(path, 0700);
        dir = opendir(path);
        struct dirent *entry;
        if (dir != NULL) {
            while ((entry = readdir(dir)) != NULL) {
                char child[4096];
                if (strcmp(entry->d_name, ".") == 0 ||
                    strcmp(entry->d_name, "..") == 0) {
                    continue;
                }
                if (join(child, sizeof child, path,
                         entry->d_name)) {
                    remove_tree(child);
                }
            }
            closedir(dir);
        }
    }
    rmdir(path);
#endif
}

#if defined(_WIN32)
static const char *APP_DEPS =
    "FROM std IMPORT deps\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"app\", version: \"0.1.0\")\n"
    "\tIMMUTABLE VALUE VARIABLE wrapper: deps::Dependency = d.path(\"wrapper\", \"../wrapper\")\n"
    "\tRETURN d.manifest(ARRAY wrapper END)\n"
    "END FUNCTION manifest\n";
static const char *WRAPPER_DEPS =
    "FROM std IMPORT deps\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"wrapper\", version: \"0.1.0\")\n"
    "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.path(\"greeter\", \"../" HOSTILE_DIR "\")\n"
    "\tRETURN d.manifest(ARRAY greeter END)\n"
    "END FUNCTION manifest\n";
#else
/* The POSIX name carries a double quote, which the manifest
   string literal must escape; the path the package manager
   receives is the unescaped name. */
static const char *APP_DEPS =
    "FROM std IMPORT deps\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"app\", version: \"0.1.0\")\n"
    "\tIMMUTABLE VALUE VARIABLE wrapper: deps::Dependency = d.path(\"wrapper\", \"../wrapper\")\n"
    "\tRETURN d.manifest(ARRAY wrapper END)\n"
    "END FUNCTION manifest\n";
static const char *WRAPPER_DEPS =
    "FROM std IMPORT deps\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"wrapper\", version: \"0.1.0\")\n"
    "\tIMMUTABLE VALUE VARIABLE greeter: deps::Dependency = d.path(\"greeter\", \"../greeter dir\\\";touch pwned;echo \\\" '$(touch pwned2)' `touch pwned3` & dépôt-日本語\")\n"
    "\tRETURN d.manifest(ARRAY greeter END)\n"
    "END FUNCTION manifest\n";
#endif

static const char *GREETER_DEPS =
    "FROM std IMPORT deps\n"
    "PUBLIC FUNCTION manifest(IMMUTABLE VALUE d: deps::Deps) RETURNS IMMUTABLE VALUE deps::Manifest:\n"
    "\td.package(\"greeter\", version: \"0.2.0\")\n"
    "\tRETURN d.manifest(ARRAY END)\n"
    "END FUNCTION manifest\n";

static const char *BUILD_FILE =
    "FROM std IMPORT build\n"
    "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
    "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
    "\tRETURN b.graph(ARRAY app END)\n"
    "END FUNCTION targets\n";

void test_regression_088_pkg_hostile_paths(void) {
    char root[256];
    char path[4096];
    char nested[4096];
    char *argv[] = {"freya", "pkg", "install", NULL};
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    int status;

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
#if defined(_WIN32)
    snprintf(root, sizeof root, "freya-pkg-hostile-%lu-%lu",
             (unsigned long)GetCurrentProcessId(),
             (unsigned long)GetTickCount());
    TEST_ASSERT_TRUE(test_make_dir(root));
#else
    snprintf(root, sizeof root, "freya-pkg-hostile-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(root));
#endif
    TEST_ASSERT_TRUE(change_dir(root));

    /* The dependency, under its hostile name, with hostile
       names inside it too. */
    TEST_ASSERT_TRUE(test_make_dir(HOSTILE_DIR));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "deps.frey"));
    TEST_ASSERT_TRUE(write_text(path, GREETER_DEPS));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "build.frey"));
    TEST_ASSERT_TRUE(write_text(path, BUILD_FILE));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "src"));
    TEST_ASSERT_TRUE(test_make_dir(path));
    TEST_ASSERT_TRUE(
        join(nested, sizeof nested, path, "greeter.frey"));
    TEST_ASSERT_TRUE(write_text(nested, "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
    	"\tRETURN \"hi\"\n"
    	"END FUNCTION greet\n"));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "sub dir"));
    TEST_ASSERT_TRUE(test_make_dir(path));
    TEST_ASSERT_TRUE(
        join(nested, sizeof nested, path, "$(touch pwned2).txt"));
    TEST_ASSERT_TRUE(write_text(nested, "nested\n"));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, ".hidden"));
    TEST_ASSERT_TRUE(write_text(path, "hidden\n"));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "empty dir"));
    TEST_ASSERT_TRUE(test_make_dir(path));
#if !defined(_WIN32)
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "run.sh"));
    TEST_ASSERT_TRUE(write_text(path, "#!/bin/sh\nexit 0\n"));
    TEST_ASSERT_EQUAL_INT(0, chmod(path, 0755));
    TEST_ASSERT_TRUE(test_make_dir("outside"));
    TEST_ASSERT_TRUE(write_text("outside/keep.txt", "keep\n"));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "link.txt"));
    TEST_ASSERT_EQUAL_INT(0, symlink("src/greeter.frey", path));
    TEST_ASSERT_TRUE(
        join(path, sizeof path, HOSTILE_DIR, "dirlink"));
    /* A contained directory link: copied as a link,
       never followed. An escaping link ("../outside")
       is refused at install since regression 128. */
    TEST_ASSERT_EQUAL_INT(0, symlink("src", path));
#endif

    /* The wrapper package: its path dependency on the
       hostile directory is transitive for the app, so the
       hostile tree is copied into the store. */
    TEST_ASSERT_TRUE(test_make_dir("wrapper"));
    TEST_ASSERT_TRUE(write_text("wrapper/deps.frey", WRAPPER_DEPS));
    TEST_ASSERT_TRUE(write_text(
        "wrapper/mod.frey",
        "PUBLIC FUNCTION wrap() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION wrap\n"));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "../store");
#else
    setenv("FREYA_PACKAGES", "../store", 1);
#endif

    /* The project, with a stale vendor tree the install must
       not touch, hostile stale names included. */
    TEST_ASSERT_TRUE(test_make_dir("app"));
    TEST_ASSERT_TRUE(change_dir("app"));
    TEST_ASSERT_TRUE(write_text("deps.frey", APP_DEPS));
    TEST_ASSERT_TRUE(write_text("build.frey", BUILD_FILE));
    TEST_ASSERT_TRUE(test_make_dir("vendor"));
    TEST_ASSERT_TRUE(test_make_dir("vendor/greeter"));
    TEST_ASSERT_TRUE(
        write_text("vendor/greeter/stale.txt", "stale\n"));
#if defined(_WIN32)
    TEST_ASSERT_TRUE(write_text(
        "vendor/greeter/& echo pwned &.txt", "stale\n"));
#else
    TEST_ASSERT_TRUE(write_text(
        "vendor/greeter/\";touch pwned;echo \".txt", "stale\n"));
#endif

    status = freya_pkg_command(3, argv, out, err);
    TEST_ASSERT_EQUAL_INT(0, status);

    /* Nothing the path spelled was executed, in the project,
       the root, or the dependency. */
    TEST_ASSERT_FALSE(path_exists("pwned"));
    TEST_ASSERT_FALSE(path_exists("pwned2"));
    TEST_ASSERT_FALSE(path_exists("pwned3"));
    TEST_ASSERT_FALSE(path_exists("../pwned"));
    TEST_ASSERT_FALSE(path_exists("../pwned2"));
    TEST_ASSERT_FALSE(path_exists("../pwned3"));

    /* The stale vendor tree is untouched: install creates
       no vendor copy and removes none. */
    TEST_ASSERT_TRUE(
        read_equals("vendor/greeter/stale.txt", "stale\n"));

    /* The store entry is the dependency tree: nested and
       hidden files and the empty directory, read-only. */
    TEST_ASSERT_TRUE(read_equals(
        "../store/greeter@0.2.0/src/greeter.frey",
                                 "EXPORT FUNCTION greet() RETURNS IMMUTABLE VALUE string:\n"
                                 "\tRETURN \"hi\"\n"
                                 "END FUNCTION greet\n"));
    TEST_ASSERT_TRUE(read_equals(
        "../store/greeter@0.2.0/sub dir/$(touch pwned2).txt", "nested\n"));
    TEST_ASSERT_TRUE(
        read_equals("../store/greeter@0.2.0/.hidden", "hidden\n"));
    TEST_ASSERT_TRUE(path_exists("../store/greeter@0.2.0/empty dir"));
    TEST_ASSERT_TRUE(path_exists("freya.lock"));
#if !defined(_WIN32)
    {
        struct stat info;
        char target[4096];
        ssize_t length;
        /* The executable bit travels with the copy. */
        TEST_ASSERT_EQUAL_INT(
            0, stat("../store/greeter@0.2.0/run.sh", &info));
        TEST_ASSERT_TRUE((info.st_mode & 0111) != 0);
        /* And read-only: no write bit survives install. */
        TEST_ASSERT_TRUE((info.st_mode & 0222) == 0);
        /* Symlinks are copied as symlinks, never followed
           into the tree they name. */
        TEST_ASSERT_EQUAL_INT(
            0, lstat("../store/greeter@0.2.0/link.txt", &info));
        TEST_ASSERT_TRUE(S_ISLNK(info.st_mode));
        length = readlink("../store/greeter@0.2.0/link.txt", target,
                          sizeof target - 1);
        TEST_ASSERT_TRUE(length > 0);
        target[length] = '\0';
        TEST_ASSERT_EQUAL_STRING("src/greeter.frey", target);
        TEST_ASSERT_EQUAL_INT(
            0, lstat("../store/greeter@0.2.0/dirlink", &info));
        TEST_ASSERT_TRUE(S_ISLNK(info.st_mode));
    }

    /* A store entry replaced by a symlink to a directory
       outside the store is refused, not emptied or
       overwritten: the outside tree survives. */
    remove_tree("../store/greeter@0.2.0");
    TEST_ASSERT_EQUAL_INT(
        0, symlink("../outside", "../store/greeter@0.2.0"));
    status = freya_pkg_command(3, argv, out, err);
    TEST_ASSERT_NOT_EQUAL_INT(0, status);
    TEST_ASSERT_TRUE(read_equals("../outside/keep.txt", "keep\n"));
    TEST_ASSERT_FALSE(path_exists("pwned"));
#endif

    TEST_ASSERT_TRUE(change_dir("../.."));
#if defined(_WIN32)
    _putenv_s("FREYA_PACKAGES", "");
#else
    unsetenv("FREYA_PACKAGES");
#endif
    remove_tree(root);
    fclose(out);
    fclose(err);
}
