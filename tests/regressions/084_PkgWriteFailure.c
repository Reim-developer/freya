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

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/tools.h"

/* Regression: the package manager's write helper ignored
   fputs and fclose failures and reported success whenever
   fopen succeeded, so freya pkg init on a full filesystem
   printed "created ..." over files that were never
   written, and freya pkg install claimed a lockfile that
   did not exist. A write that fails at flush time is a
   failure. */

void test_regression_084_pkg_write_failure(void) {
#if defined(_WIN32)
    /* No /dev/full equivalent; the POSIX case pins the
       flush-failure path. */
    return;
#else
    char dir[] = "freya-pkg-write-test-XXXXXX";
    char *argv[] = {"freya", "pkg", "init", "app", NULL};
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    int status;

    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    TEST_ASSERT_EQUAL_INT(0, chdir(dir));
    /* deps.frey is a symlink to a device that accepts the
       open and fails every write with ENOSPC. It is not a
       regular file, so scaffolding proceeds to the write. */
    TEST_ASSERT_EQUAL_INT(0, symlink("/dev/full", "deps.frey"));
    status = freya_pkg_command(4, argv, out, err);
    TEST_ASSERT_EQUAL_INT(1, status);
    /* The failure stops scaffolding: no build.frey follows
       a deps.frey that was never written. */
    TEST_ASSERT_EQUAL_INT(-1, access("build.frey", F_OK));
    unlink("deps.frey");
    TEST_ASSERT_EQUAL_INT(0, chdir(".."));
    rmdir(dir);
    fclose(out);
    fclose(err);
#endif
}
