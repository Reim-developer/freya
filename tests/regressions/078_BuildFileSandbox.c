#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "unity.h"
#include "freya/build_file.h"
#include "freya/core.h"
#include "../test_util.h"

/* Regression: a build description that can read the
   filesystem, the environment, or the network while it
   declares the module tree and test targets makes the
   declared graph unknowable. build.frey analysis
   therefore runs in the embedding sandbox with no
   capabilities, may import only std/build, and returns
   a declarative graph the host validates: duplicate
   targets, glob paths, and paths escaping the project
   root are analysis errors. */

static char work_dir[256];

typedef struct {
    int status;
    char diagnostics[4096];
    FreyaDeclaredGraph graph;
} Analysis;

static Analysis analyze(const char *source) {
    Analysis result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    char path[512];
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    test_write_file_in(work_dir, "build.frey", source);
    snprintf(path, sizeof path, "%s/build.frey", work_dir);
    freya_diag_init(&diags);
    result.status = freya_analyze_build_file(
        arena, path, &result.graph, &diags);
    result.diagnostics[0] = '\0';
    for (i = 0; i < diags.items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&diags.items, i);
        used += (size_t)snprintf(
            result.diagnostics + used,
            sizeof result.diagnostics - used, "%s\n",
            diag->message);
    }
    freya_arena_free(arena);
    return result;
}

static void expect_analysis_error(const char *source,
                         const char *needle) {
    Analysis result = analyze(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, needle);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
    freya_declared_graph_free(&result.graph);
}

void test_regression_078_build_file_sandbox(void) {
    long pid;
    Analysis result;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-078-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    test_make_dir_in(work_dir, "src");
    test_make_dir_in(work_dir, "lib");
    test_write_file_in(work_dir, "lib/core.frey",
               "PUBLIC FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 42\n"
               "END FUNCTION answer\n");
    test_write_file_in(work_dir, "src/main.frey",
               "FROM core IMPORT core\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(core::answer())\n"
               "END FUNCTION main\n");

    /* A valid graph: a crate in the module tree and a
       declared test target. */
    result = analyze(
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tIMMUTABLE VALUE VARIABLE tests: build::Target = b.freya_test(\"core-tests\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY tests END)\n"
        "END FUNCTION targets\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_INT(1, (int)result.graph.target_count);
    TEST_ASSERT_EQUAL_STRING(
        "core-tests", result.graph.targets[0].name);
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        freya_diag_init(&diags);
        TEST_ASSERT_EQUAL_INT(
            0, freya_declared_graph_prepare(arena, &result.graph,
                                            &diags));
        freya_arena_free(arena);
    }
    freya_declared_graph_free(&result.graph);

    /* Hostile analysis: file and environment access are
       denied, by import restriction and by capability. */
    expect_analysis_error(
        "FROM std IMPORT build\n"
        "FROM std IMPORT fs\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n",
        "not allowed in a build file");
    expect_analysis_error(
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE home: string = env(\"HOME\").value_or(EMPTY STRING)\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(home, entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n",
        "capability");
    expect_analysis_error(
        "FROM std IMPORT build\n"
        "PRIVATE NATIVE FUNCTION steal() RETURNS IMMUTABLE VALUE string\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n",
        "not allowed in a build file");

    /* Graph validation: glob, escape, and duplicate. */
    expect_analysis_error(
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/*.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n",
        "glob");
    expect_analysis_error(
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"../outside.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n",
        "escapes the project root");
    expect_analysis_error(
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tIMMUTABLE VALUE VARIABLE a: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tIMMUTABLE VALUE VARIABLE c: build::Target = b.freya_test(\"app\", entry: \"lib/core.frey\")\n"
        "\tRETURN b.graph(ARRAY a, c END)\n"
        "END FUNCTION targets\n",
        "duplicate build target");
}
