#ifndef FREYA_TEST_UTIL_H
#define FREYA_TEST_UTIL_H

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#if defined(_WIN32)
#include <direct.h>
#endif

#include "unity.h"

#include "freya/checker.h"
#include "freya/comptime.h"
#include "freya/core.h"
#include "freya/compiler.h"
#include "freya/jit.h"
#include "freya/vm.h"
#include "freya/loader.h"
#include "freya/parser.h"

typedef struct {
    int status; /* 0 ok, 1 program error */
    char output[4096];
    char diagnostics[4096];
    FreyaVmStats stats;
} RunResult;

static inline RunResult run_source_policy(
    const char *source, int jit_enabled, size_t jit_threshold,
    const FreyaLoadPolicy *policy) {
    RunResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaParseResult parsed;
    FILE *capture;
    long size;
    memset(&result, 0, sizeof result);
    freya_diag_init(&diags);
    freya_comptime_register();
    /* Load through the module loader, exactly like the CLI, so a
       test program imports std/<module> the way user code does.
       The entry name is test.frey in the working directory;
       std imports resolve through the runfiles std_files data. */
    memset(&parsed, 0, sizeof parsed);
    if (freya_load_program_source_with_policy(
            arena, "test.frey", source, strlen(source), policy,
            &parsed.program, &diags) != 0) {
        /* Diagnostics already recorded; checking is skipped by
           the error test below. */
    }
    if (!freya_diag_has_errors(&diags)) {
        freya_check(arena, &parsed.program, &diags);
    }
    if (freya_diag_has_errors(&diags)) {
        capture = tmpfile();
        freya_diag_print(&diags, "test.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got = fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        result.status = 1;
        freya_arena_free(arena);
        return result;
    }
    capture = tmpfile();
    {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &parsed.program, &diags);
        if (compiled == NULL) {
            result.status = 1;
        } else {
            {
                FreyaVmOptions options;

                memset(&options, 0, sizeof options);
                options.jit_enabled = jit_enabled;
                options.program_args = NULL;
                options.program_arg_count = 0;
                options.jit_threshold = jit_threshold;
                options.jit =
                    jit_enabled ? freya_jit_interface() : NULL;
                result.status = freya_vm_run_with_options(
                    arena, compiled, &diags, capture, options,
                    &result.stats);
            }
            freya_compiled_program_free(compiled);
        }
    }
    fflush(capture);
    size = ftell(capture);
    rewind(capture);
    if (size > 0) {
        size_t want = (size_t)size < sizeof result.output - 1
                          ? (size_t)size
                          : sizeof result.output - 1;
        size_t got = fread(result.output, 1, want, capture);
        result.output[got] = '\0';
    }
    fclose(capture);
    if (freya_diag_has_errors(&diags)) {
        capture = tmpfile();
        freya_diag_print(&diags, "test.frey", capture);
        fflush(capture);
        size = ftell(capture);
        rewind(capture);
        if (size > 0) {
            size_t want = (size_t)size < sizeof result.diagnostics - 1
                              ? (size_t)size
                              : sizeof result.diagnostics - 1;
            size_t got = fread(result.diagnostics, 1, want, capture);
            result.diagnostics[got] = '\0';
        }
        fclose(capture);
        result.status = 1;
    }
    freya_arena_free(arena);
    return result;
}


static inline RunResult run_source_options(const char *source,
                                           int jit_enabled,
                                           size_t jit_threshold) {
    return run_source_policy(source, jit_enabled,
                             jit_threshold, NULL);
}

static inline RunResult run_source(const char *source) {
    return run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
}

/* Loads like the native build host's executor entry: the
   internal std executor modules are importable. Only for
   regressions of executor internals; user code gets the
   confinement diagnostic. */
static inline RunResult run_source_internal_std(
    const char *source) {
    FreyaLoadPolicy policy;
    policy.allowed_std_module = NULL;
    policy.file_kind = NULL;
    policy.allow_internal_std_modules = 1;
    return run_source_policy(source, 1,
                             FREYA_JIT_DEFAULT_THRESHOLD,
                             &policy);
}

/* Shared test helpers: one contract per name, the strictest
   the per-file copies asserted. expect_output requires exit
   status 0, exact stdout, and empty diagnostics.
   expect_error requires status 1, empty stdout, and a
   diagnostic containing the needle; a program that prints
   before failing uses expect_error_after_output, which
   pins that stdout exactly instead of ignoring it. */

static inline void expect_output(const char *source,
                                 const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static inline void expect_error(const char *source,
                                const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

static inline void expect_error_after_output(
    const char *source, const char *expected_output,
    const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected_output, result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

/* Creates one directory; an existing directory is success,
   so staging the same tree twice is not a failure. Returns
   1 when the directory is there afterwards. */
static inline int test_make_dir(const char *path) {
#if defined(_WIN32)
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return mkdir(path, 0777) == 0 || errno == EEXIST;
#endif
}

static inline void test_join_test_path(char *path, size_t capacity,
                                       const char *dir,
                                       const char *relative) {
    int written = snprintf(path, capacity, "%s/%s", dir, relative);
    TEST_ASSERT_TRUE(written > 0 &&
                     (size_t)written < capacity);
}

static inline void test_make_dir_in(const char *dir,
                                    const char *relative) {
    char path[1024];
    test_join_test_path(path, sizeof path, dir, relative);
    TEST_ASSERT_TRUE_MESSAGE(test_make_dir(path), path);
}

static inline void test_write_file(const char *path,
                                   const char *text) {
    FILE *file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(file, path);
    TEST_ASSERT_TRUE(fputs(text, file) >= 0);
    TEST_ASSERT_EQUAL_INT(0, fclose(file));
}

static inline void test_write_file_in(const char *dir,
                                      const char *relative,
                                      const char *text) {
    char path[1024];
    test_join_test_path(path, sizeof path, dir, relative);
    test_write_file(path, text);
}

#endif
