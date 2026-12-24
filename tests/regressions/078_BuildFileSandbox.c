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

/* Regression: a build description that can read the
   filesystem, the environment, or the network while it
   declares targets makes the cache key unknowable and the
   stale build silent. build.frey analysis therefore runs
   in the embedding sandbox with no capabilities, may
   import only std/build, and returns a declarative graph
   the host validates: duplicate targets, dependency
   cycles, unknown dependencies, glob paths, paths
   escaping the project root, and custom actions without
   declared outputs are analysis errors. Strict
   dependencies are prepared the same way: importing
   another target's entry without naming it in deps
   fails before anything executes. */

static char work_dir[256];

static void write_file(const char *relative, const char *text) {
    char path[512];
    FILE *file;
    snprintf(path, sizeof path, "%s/%s", work_dir, relative);
    file = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(file);
    fputs(text, file);
    fclose(file);
}

static void make_dir(const char *relative) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s", work_dir, relative);
#if defined(_WIN32)
    _mkdir(path);
#else
    mkdir(path, 0700);
#endif
}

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
    write_file("build.frey", source);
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

static void expect_error(const char *source,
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
    make_dir("src");
    make_dir("lib");
    write_file("lib/core.frey",
               "public function answer() -> int:\n"
               "\treturn 42\n"
               "end\n");
    write_file("src/main.frey",
               "import core from core\n"
               "private function main() -> void:\n"
               "\tprint(core::answer())\n"
               "end\n");

    /* A valid graph: explicit backend, library, binary
       with a label dependency and a profile override,
       and a custom action with declared argv, inputs,
       outputs, and environment. */
    result = analyze(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.set_backend(build::Backend::Native)\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tvar core: build::Target = b.freya_library("
        "\"core\", entry: \"lib/core.frey\")\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\", "
        "deps: [\"//lib:core\"])"
        ".with_profile(build::Profile::Debug)\n"
        "\tvar gen: build::Target = b.custom_action("
        "\"gen\", argv: [\"tool\", \"@input0@\", "
        "\"@output0@\"], inputs: [\"lib/core.frey\"], "
        "outputs: [\"generated/out.txt\"], "
        "env: [\"MODE=fast\"])\n"
        "\treturn b.graph([core, app, gen])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_BACKEND_NATIVE,
                          result.graph.backend);
    TEST_ASSERT_EQUAL_INT(3, (int)result.graph.target_count);
    TEST_ASSERT_EQUAL_STRING(
        "core", result.graph.targets[1].deps.items[0]);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_PROFILE_DEBUG,
                          result.graph.targets[1].profile);
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        freya_diag_init(&diags);
        TEST_ASSERT_EQUAL_INT(
            0, freya_declared_graph_prepare(arena, &result.graph,
                                            &diags));
        TEST_ASSERT_TRUE(
            result.graph.targets[1].module_files.count >= 2);
        freya_arena_free(arena);
    }
    freya_declared_graph_free(&result.graph);

    /* Hostile analysis: file and environment access are
       denied, by import restriction and by capability. */
    expect_error(
        "import std::build from std as build\n"
        "import std::fs from std as fs\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\")\n"
        "\treturn b.graph([app])\n"
        "end\n",
        "not allowed in a build file");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar home: string = env(\"HOME\").unwrap_or(\"\")\n"
        "\tvar app: build::Target = b.freya_binary(home, "
        "entry: \"src/main.frey\")\n"
        "\treturn b.graph([app])\n"
        "end\n",
        "capability");
    expect_error(
        "import std::build from std as build\n"
        "private host function steal() -> string\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\")\n"
        "\treturn b.graph([app])\n"
        "end\n",
        "not allowed in a build file");

    /* Graph validation: glob, escape, duplicate, cycle,
       unknown dependency, unknown backend, and a custom
       action without outputs. */
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/*.frey\")\n"
        "\treturn b.graph([app])\n"
        "end\n",
        "glob");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"../outside.frey\")\n"
        "\treturn b.graph([app])\n"
        "end\n",
        "escapes the project root");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar a: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\")\n"
        "\tvar c: build::Target = b.freya_library("
        "\"app\", entry: \"lib/core.frey\")\n"
        "\treturn b.graph([a, c])\n"
        "end\n",
        "duplicate build target");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar a: build::Target = b.freya_library("
        "\"a\", entry: \"lib/core.frey\", deps: [\":c\"])\n"
        "\tvar c: build::Target = b.freya_library("
        "\"c\", entry: \"lib/core.frey\", deps: [\":a\"])\n"
        "\treturn b.graph([a, c])\n"
        "end\n",
        "dependency cycle");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar a: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\", "
        "deps: [\":missing\"])\n"
        "\treturn b.graph([a])\n"
        "end\n",
        "unknown target");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar a: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\")\n"
        "\treturn build::Graph { backend: \"make\", "
        "profile: \"release\", targets: [a], modules: [], config: [] }\n"
        "end\n",
        "backend 'make' is not available");
    expect_error(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar g: build::Target = b.custom_action("
        "\"gen\", argv: [\"tool\"])\n"
        "\treturn b.graph([g])\n"
        "end\n",
        "declares no outputs");

    /* Strict dependencies: importing the library entry
       without declaring the dependency fails prepare. */
    result = analyze(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tvar core: build::Target = b.freya_library("
        "\"core\", entry: \"lib/core.frey\")\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\")\n"
        "\treturn b.graph([core, app])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    {
        FreyaArena *arena = freya_arena_new();
        FreyaDiagList diags;
        size_t i;
        int found = 0;
        freya_diag_init(&diags);
        TEST_ASSERT_EQUAL_INT(
            1, freya_declared_graph_prepare(arena, &result.graph,
                                            &diags));
        for (i = 0; i < diags.items.count; i++) {
            const FreyaDiag *diag =
                (const FreyaDiag *)freya_vec_get(&diags.items,
                                                 i);
            if (strstr(diag->message,
                       "without depending on it") != NULL) {
                found = 1;
            }
        }
        TEST_ASSERT_TRUE(found);
        freya_arena_free(arena);
    }
    freya_declared_graph_free(&result.graph);
}
