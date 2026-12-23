#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "testing/runner.h"
#include "unity.h"

/* Regression: POSIX test discovery classified entries with
   lstat and accepted only regular files, so a symlinked
   *_test.frey file was invisible. Bazel runfiles trees link
   every source file, so the declared std suite reported
   "no tests found" under bazel test on every POSIX runner
   while passing from a real checkout and on Windows, whose
   discovery branch never excluded reparse-point files.
   Symlinked directories stay unfollowed (a link cycle must
   not loop discovery); a symlinked test file is a test. */

void test_regression_096_symlinked_test_discovery(void) {
#if defined(_WIN32)
    /* The Windows branch already discovers reparse-point
       files; there is no symlink fixture to build here. */
    TEST_ASSERT_TRUE(1);
#else
    char root_template[] = "freya-regression-096-XXXXXX";
    char *root = mkdtemp(root_template);
    char real_path[512];
    char link_path[512];
    char dir_path[256];
    const char *paths[1];
    FreyaTestOptions options;
    FILE *file;
    int status;

    TEST_ASSERT_NOT_NULL(root);
    snprintf(real_path, sizeof real_path, "%s/real.frey", root);
    snprintf(dir_path, sizeof dir_path, "%s/suite", root);
    snprintf(link_path, sizeof link_path, "%s/linked_test.frey",
             dir_path);
    file = fopen(real_path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    TEST_ASSERT_TRUE(fputs("test \"linked\":\n"
                           "\tassert_true(true)\n"
                           "end\n",
                           file) != EOF);
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
    TEST_ASSERT_EQUAL_INT(0, mkdir(dir_path, 0777));
    TEST_ASSERT_EQUAL_INT(0, symlink("../real.frey", link_path));

    memset(&options, 0, sizeof options);
    options.list_only = 1;
    options.jit_enabled = 1;
    paths[0] = dir_path;
    status = freya_test_command(paths, 1, options);

    TEST_ASSERT_EQUAL_INT(0, unlink(link_path));
    TEST_ASSERT_EQUAL_INT(0, rmdir(dir_path));
    TEST_ASSERT_EQUAL_INT(0, unlink(real_path));
    TEST_ASSERT_EQUAL_INT(0, rmdir(root));
    TEST_ASSERT_EQUAL_INT(0, status);
#endif
}
