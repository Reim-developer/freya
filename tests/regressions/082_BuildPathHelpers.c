#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/build_file.h"

/* Regression: the build CLI and the native executor host
   each carried their own join-path, make-parent-directories,
   and profile-name helpers, and the copies had drifted: the
   CLI copy tried to create a bare Windows drive letter
   ("C:") as a directory and reported failure for every
   absolute output path under a drive root, while the host
   copy skipped it. One shared implementation now owns the
   separator and drive-letter rules. */

static void assert_join(const char *left, const char *right,
                        const char *expected) {
    char *joined = freya_build_join_path(left, right);
    TEST_ASSERT_NOT_NULL(joined);
    TEST_ASSERT_EQUAL_STRING(expected, joined);
    free(joined);
}

void test_regression_082_build_path_helpers(void) {
    char root[512];
    char nested[768];
    char file_path[1024];
    struct stat info;

    assert_join("out", "gen/app.cpp", "out/gen/app.cpp");
    assert_join("out/", "gen/app.cpp", "out/gen/app.cpp");
    assert_join("out\\", "gen/app.cpp", "out\\gen/app.cpp");
    assert_join("", "gen/app.cpp", "gen/app.cpp");
    assert_join("/", "gen/app.cpp", "/gen/app.cpp");
    TEST_ASSERT_EQUAL_STRING(
        "debug", freya_build_profile_name(
                     FREYA_BUILD_PROFILE_DEBUG));
    TEST_ASSERT_EQUAL_STRING(
        "release", freya_build_profile_name(
                       FREYA_BUILD_PROFILE_RELEASE));

    /* A file with no parent component needs no directories,
       and neither does one directly under the root. */
    TEST_ASSERT_TRUE(
        freya_build_make_parent_directories("app.cpp"));
    TEST_ASSERT_TRUE(
        freya_build_make_parent_directories("/app.cpp"));
    TEST_ASSERT_FALSE(freya_build_make_directories(""));
    TEST_ASSERT_FALSE(freya_build_make_directories(NULL));

#if defined(_WIN32)
    snprintf(root, sizeof root, "freya-path-test-%lu",
             (unsigned long)GetCurrentProcessId());
#else
    snprintf(root, sizeof root, "freya-path-test-%ld",
             (long)getpid());
#endif
    snprintf(nested, sizeof nested, "%s/a/b/c", root);
    snprintf(file_path, sizeof file_path, "%s/app.cpp",
             nested);
    TEST_ASSERT_TRUE(
        freya_build_make_parent_directories(file_path));
    TEST_ASSERT_EQUAL_INT(0, stat(nested, &info));
    /* Existing directories count as success, so a second
       call over the same chain still succeeds. */
    TEST_ASSERT_TRUE(
        freya_build_make_parent_directories(file_path));
    TEST_ASSERT_TRUE(freya_build_make_directories(nested));

#if defined(_WIN32)
    _rmdir(nested);
    snprintf(nested, sizeof nested, "%s/a/b", root);
    _rmdir(nested);
    snprintf(nested, sizeof nested, "%s/a", root);
    _rmdir(nested);
    _rmdir(root);
#else
    rmdir(nested);
    snprintf(nested, sizeof nested, "%s/a/b", root);
    rmdir(nested);
    snprintf(nested, sizeof nested, "%s/a", root);
    rmdir(nested);
    rmdir(root);
#endif
}
