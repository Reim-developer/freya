#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "unity.h"

/* Regression: Freya is VM and JIT only. The removed build
   target form is a plain unknown-target error with no
   migration hint, and it writes nothing: on the previous
   surface this command generated a project and exited 0,
   so this test fails there. The removed cross-compile and
   generated-kind flags are plain unknown-option errors. */

int freya_cli_main(int argc, char **argv);

#if defined(_WIN32)
#define reg_dup _dup
#define reg_dup2 _dup2
#define reg_close _close
#define reg_fileno _fileno
#else
#define reg_dup dup
#define reg_dup2 dup2
#define reg_close close
#define reg_fileno fileno
#endif

typedef struct {
    int status;
    char out[4096];
    char err[4096];
} CliCapture;

static CliCapture run_cli(char *const argv[]) {
    CliCapture result;
    FILE *out = tmpfile();
    FILE *err = tmpfile();
    int saved_out;
    int saved_err;
    int argc = 0;
    size_t got;
    memset(&result, 0, sizeof result);
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_NOT_NULL(err);
    while (argv[argc] != NULL) {
        argc++;
    }
    fflush(stdout);
    fflush(stderr);
    saved_out = reg_dup(reg_fileno(stdout));
    saved_err = reg_dup(reg_fileno(stderr));
    TEST_ASSERT_TRUE(saved_out >= 0 && saved_err >= 0);
    TEST_ASSERT_TRUE(reg_dup2(reg_fileno(out),
                              reg_fileno(stdout)) >= 0);
    TEST_ASSERT_TRUE(reg_dup2(reg_fileno(err),
                              reg_fileno(stderr)) >= 0);
    result.status = freya_cli_main(argc, (char **)argv);
    fflush(stdout);
    fflush(stderr);
    TEST_ASSERT_TRUE(reg_dup2(saved_out,
                              reg_fileno(stdout)) >= 0);
    TEST_ASSERT_TRUE(reg_dup2(saved_err,
                              reg_fileno(stderr)) >= 0);
    reg_close(saved_out);
    reg_close(saved_err);
    rewind(out);
    got = fread(result.out, 1, sizeof result.out - 1, out);
    result.out[got] = '\0';
    rewind(err);
    got = fread(result.err, 1, sizeof result.err - 1, err);
    result.err[got] = '\0';
    fclose(out);
    fclose(err);
    return result;
}

void test_regression_142_build_target_removed(void) {
    char *target_argv[] = {(char *)"freya", (char *)"build",
                           (char *)"--target", (char *)"cpp",
                           (char *)"hello.frey", NULL};
    char *equals_argv[] = {(char *)"freya", (char *)"build",
                           (char *)"--target=cpp",
                           (char *)"hello.frey", NULL};
    char *triple_argv[] = {(char *)"freya", (char *)"build",
                           (char *)"--target-triple",
                           (char *)"x86_64-unknown-linux-gnu",
                           NULL};
    char *kind_argv[] = {(char *)"freya", (char *)"build",
                         (char *)"--kind", (char *)"library",
                         NULL};
    CliCapture result = run_cli(target_argv);
    TEST_ASSERT_EQUAL_INT(2, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.out);
    TEST_ASSERT_NOT_NULL(
        strstr(result.err, "unknown target 'cpp'"));
    TEST_ASSERT_NULL(strstr(result.err, "instead"));
    TEST_ASSERT_NULL(strstr(result.err, "freya run"));

    result = run_cli(equals_argv);
    TEST_ASSERT_EQUAL_INT(2, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.err, "unknown target 'cpp'"));

    result = run_cli(triple_argv);
    TEST_ASSERT_EQUAL_INT(2, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.err, "unknown option '--target-triple'"));

    result = run_cli(kind_argv);
    TEST_ASSERT_EQUAL_INT(2, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.err, "unknown option '--kind'"));
}
