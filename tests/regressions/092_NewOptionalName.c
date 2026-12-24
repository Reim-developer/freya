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
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/tools.h"

/* Regression: project scaffolding had two commands for one
   shape -- freya pkg init [name] in the current directory
   and freya new <name> in ./<name> -- so the current-
   directory form hid under the package manager. freya new
   takes an optional name now: bare scaffolds the current
   directory (package "app"), named scaffolds ./<name>, and
   freya pkg init is diagnosed with the migration instead
   of scaffolding. */

static int path_exists(const char *path) {
#if defined(_WIN32)
    return _access(path, 0) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

static int change_dir(const char *path) {
#if defined(_WIN32)
    return _chdir(path) == 0;
#else
    return chdir(path) == 0;
#endif
}

static int file_contains(const char *path, const char *needle) {
    char buffer[4096];
    size_t length;
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    length = fread(buffer, 1, sizeof buffer - 1, file);
    fclose(file);
    buffer[length] = '\0';
    return strstr(buffer, needle) != NULL;
}

static int stream_contains(FILE *stream, const char *needle) {
    char buffer[4096];
    size_t length;
    fflush(stream);
    rewind(stream);
    length = fread(buffer, 1, sizeof buffer - 1, stream);
    buffer[length] = '\0';
    return strstr(buffer, needle) != NULL;
}

static void remove_file(const char *path) {
#if defined(_WIN32)
    DeleteFileA(path);
#else
    unlink(path);
#endif
}

static void remove_dir(const char *path) {
#if defined(_WIN32)
    _rmdir(path);
#else
    rmdir(path);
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

static void remove_project(const char *root) {
    char path[512];
    snprintf(path, sizeof path, "%s/src/main.frey", root);
    remove_file(path);
    snprintf(path, sizeof path, "%s/src", root);
    remove_dir(path);
    snprintf(path, sizeof path, "%s/deps.frey", root);
    remove_file(path);
    snprintf(path, sizeof path, "%s/build.frey", root);
    remove_file(path);
    snprintf(path, sizeof path, "%s/.gitignore", root);
    remove_file(path);
}

void test_regression_092_new_optional_name(void) {
    char dir[256];
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    char *pkg_init[] = {"freya", "pkg", "init", NULL};
    char *pkg_init_named[] = {"freya", "pkg", "init", "demo",
                              NULL};
    char *new_bare[] = {"freya", "new", NULL};
    char *new_named[] = {"freya", "new", "demo", NULL};
    char *new_extra[] = {"freya", "new", "a", "b", NULL};
    char *new_option[] = {"freya", "new", "--help", NULL};
    char *new_empty[] = {"freya", "new", "", NULL};
    char *new_path[] = {"freya", "new", "a/b", NULL};
    char *new_existing_file[] = {"freya", "new", "deps.frey",
                                 NULL};

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
#if defined(_WIN32)
    snprintf(dir, sizeof dir, "freya-new-optional-%lu",
             (unsigned long)GetCurrentProcessId());
    TEST_ASSERT_EQUAL_INT(0, _mkdir(dir));
#else
    snprintf(dir, sizeof dir, "freya-new-optional-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
#endif
    TEST_ASSERT_TRUE(change_dir(dir));

    /* The removed command scaffolds nothing and names the
       replacement, with or without its old name argument. */
    TEST_ASSERT_EQUAL_INT(
        2, freya_pkg_command(3, pkg_init, out, err));
    TEST_ASSERT_TRUE(stream_contains(err, "freya new"));
    TEST_ASSERT_FALSE(path_exists("deps.frey"));
    TEST_ASSERT_EQUAL_INT(
        2, freya_pkg_command(4, pkg_init_named, out, err));
    TEST_ASSERT_FALSE(path_exists("deps.frey"));
    TEST_ASSERT_FALSE(path_exists("demo"));

    /* Malformed names are usage errors that create
       nothing: extra arguments, an option spelling, an
       empty name, and a path instead of a name. */
    TEST_ASSERT_EQUAL_INT(
        2, freya_new_command(4, new_extra, out, err));
    TEST_ASSERT_EQUAL_INT(
        2, freya_new_command(3, new_option, out, err));
    TEST_ASSERT_FALSE(path_exists("--help"));
    TEST_ASSERT_EQUAL_INT(
        2, freya_new_command(3, new_empty, out, err));
    TEST_ASSERT_EQUAL_INT(
        2, freya_new_command(3, new_path, out, err));
    TEST_ASSERT_FALSE(path_exists("a"));

    /* Bare freya new scaffolds the current directory as
       package "app", and refuses to scaffold over it. */
    TEST_ASSERT_EQUAL_INT(
        0, freya_new_command(2, new_bare, out, err));
    TEST_ASSERT_TRUE(
        file_contains("deps.frey", "d.package(\"app\""));
    TEST_ASSERT_TRUE(path_exists("build.frey"));
    TEST_ASSERT_TRUE(path_exists("src/main.frey"));
    /* The scaffold ignores the generated directories a
       consumer otherwise commits by accident: daemon state
       and build artifacts. Installed packages live in the
       FreyaPackages store outside the project, so no clone
       or vendor directory is generated or listed. */
    TEST_ASSERT_FALSE(
        file_contains(".gitignore", ".freya-git/"));
    TEST_ASSERT_TRUE(
        file_contains(".gitignore", ".freya-daemon/"));
    TEST_ASSERT_TRUE(file_contains(".gitignore", "build/"));
    TEST_ASSERT_FALSE(
        file_contains(".gitignore", "vendor/"));
    TEST_ASSERT_EQUAL_INT(
        1, freya_new_command(2, new_bare, out, err));

    /* Named freya new scaffolds ./<name> as that package,
       and refuses an existing directory or file. */
    TEST_ASSERT_EQUAL_INT(
        0, freya_new_command(3, new_named, out, err));
    TEST_ASSERT_TRUE(file_contains("demo/deps.frey",
                                   "d.package(\"demo\""));
    TEST_ASSERT_TRUE(path_exists("demo/build.frey"));
    TEST_ASSERT_TRUE(path_exists("demo/src/main.frey"));
    TEST_ASSERT_EQUAL_INT(
        1, freya_new_command(3, new_named, out, err));
    TEST_ASSERT_EQUAL_INT(
        1, freya_new_command(3, new_existing_file, out, err));

    TEST_ASSERT_FALSE(
        file_contains("demo/.gitignore", ".freya-git/"));
    TEST_ASSERT_TRUE(
        file_contains("demo/.gitignore", ".freya-daemon/"));

    /* A .gitignore the directory already carries is the
       developer's: bare scaffolding leaves it untouched. */
    {
        char kept[512];
        snprintf(kept, sizeof kept, "%s-kept", dir);
#if defined(_WIN32)
        TEST_ASSERT_EQUAL_INT(0, _mkdir(kept));
#else
        TEST_ASSERT_EQUAL_INT(0, mkdir(kept, 0777));
#endif
        TEST_ASSERT_TRUE(change_dir(kept));
        TEST_ASSERT_TRUE(write_text(".gitignore", "custom\n"));
        TEST_ASSERT_EQUAL_INT(
            0, freya_new_command(2, new_bare, out, err));
        TEST_ASSERT_TRUE(file_contains(".gitignore", "custom"));
        TEST_ASSERT_FALSE(
            file_contains(".gitignore", ".freya-git/"));
        remove_project(".");
        TEST_ASSERT_TRUE(change_dir(".."));
        remove_dir(kept);
    }

    remove_project("demo");
    remove_dir("demo");
    remove_project(".");
    TEST_ASSERT_TRUE(change_dir(".."));
    remove_dir(dir);
    fclose(out);
    fclose(err);
}
