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

/* Regression: one declared graph must describe the same
   build to every backend. The merged intermediate graph
   carries the library as a static archive, the binary with
   its ordering dependency and per-target profile, and the
   custom action with declared argv, inputs, outputs, and
   environment; CMake renders all of it, Bazel renders the
   custom action as a genrule, and a declared environment
   Bazel cannot spell is a diagnostic rather than a silent
   drop. Target selection keeps the selected target and
   its transitive dependencies only. */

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

static const char *project_file(const FreyaCppProject *project,
                                const char *path) {
    size_t i;
    for (i = 0; i < project->file_count; i++) {
        if (strcmp(project->files[i].path, path) == 0) {
            return project->files[i].content;
        }
    }
    return NULL;
}

static FreyaDeclaredGraph analyze_graph(const char *source) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaDeclaredGraph graph;
    char path[512];
    write_file("build.frey", source);
    snprintf(path, sizeof path, "%s/build.frey", work_dir);
    freya_diag_init(&diags);
    TEST_ASSERT_EQUAL_INT(
        0, freya_analyze_build_file(arena, path, &graph, &diags));
    TEST_ASSERT_EQUAL_INT(
        0, freya_declared_graph_prepare(arena, &graph, &diags));
    freya_arena_free(arena);
    return graph;
}

void test_regression_079_declared_graph_backends(void) {
    long pid;
    FreyaDeclaredGraph graph;
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaCppProject project;
    const char *cmake_lists;
    const FreyaBuildTarget *core;
    const FreyaBuildTarget *app;
    const FreyaBuildTarget *gen;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-079-%ld-%ld", pid,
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
    write_file("input.txt", "hello\n");

    graph = analyze_graph(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tvar core: build::Target = b.freya_library("
        "\"core\", entry: \"lib/core.frey\")\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\", deps: [\":core\"])"
        ".with_profile(build::Profile::Debug)\n"
        "\tvar gen: build::Target = b.custom_action("
        "\"gen\", argv: [\"tool\", \"@input0@\", "
        "\"@output0@\"], inputs: [\"input.txt\"], "
        "outputs: [\"generated/out.txt\"], "
        "env: [\"MODE=fast\"])\n"
        "\treturn b.graph([core, app, gen])\n"
        "end\n");
    arena = freya_arena_new();
    freya_diag_init(&diags);
    TEST_ASSERT_TRUE(freya_generate_declared_project(
        arena, &graph, FREYA_BUILD_BACKEND_CMAKE, "../", &diags,
        &project));
    cmake_lists = project_file(&project, "CMakeLists.txt");
    TEST_ASSERT_NOT_NULL(cmake_lists);
    core = freya_build_graph_find(&project.graph, "core");
    app = freya_build_graph_find(&project.graph, "app");
    gen = freya_build_graph_find(&project.graph, "gen");
    TEST_ASSERT_NOT_NULL(core);
    TEST_ASSERT_NOT_NULL(app);
    TEST_ASSERT_NOT_NULL(gen);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_TARGET_STATIC_LIBRARY,
                          core->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_TARGET_EXECUTABLE,
                          app->kind);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_PROFILE_DEBUG,
                          app->profile);
    TEST_ASSERT_TRUE(app->profile_explicit);
    TEST_ASSERT_EQUAL_INT(1, (int)app->order_dependencies.count);
    TEST_ASSERT_EQUAL_STRING(
        "core", app->order_dependencies.items[0]);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_TARGET_CUSTOM_ACTION,
                          gen->kind);
    TEST_ASSERT_EQUAL_STRING("../input.txt",
                             gen->inputs.items[0]);
    TEST_ASSERT_EQUAL_STRING("../generated/out.txt",
                             gen->outputs.items[0]);
    TEST_ASSERT_NOT_NULL(strstr(cmake_lists, "add_custom_command"));
    TEST_ASSERT_NOT_NULL(strstr(cmake_lists, "cmake -E env") ==
                                 NULL
                             ? strstr(cmake_lists, "-E env")
                             : strstr(cmake_lists, "cmake -E env"));
    TEST_ASSERT_NOT_NULL(strstr(cmake_lists, "MODE=fast"));
    TEST_ASSERT_NOT_NULL(
        strstr(cmake_lists, "add_dependencies(app \"core\")"));
    TEST_ASSERT_NOT_NULL(
        project_file(&project, "gen/core/src/freya_runtime.cpp"));
    TEST_ASSERT_NOT_NULL(
        project_file(&project, "gen/app/src/main.cpp"));
    TEST_ASSERT_NULL(
        project_file(&project, "gen/core/src/main.cpp"));
    freya_cpp_project_free(&project);

    /* Bazel cannot spell a declared custom environment in
       V1: generation fails with a diagnostic. */
    freya_diag_init(&diags);
    TEST_ASSERT_FALSE(freya_generate_declared_project(
        arena, &graph, FREYA_BUILD_BACKEND_BAZEL, "", &diags,
        &project));
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_arena_free(arena);
    freya_declared_graph_free(&graph);

    /* Without the environment, Bazel renders the genrule
       with declared inputs and outputs. */
    graph = analyze_graph(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tvar gen: build::Target = b.custom_action("
        "\"gen\", argv: [\"tool\", \"@input0@\", "
        "\"@output0@\"], inputs: [\"input.txt\"], "
        "outputs: [\"generated/out.txt\"])\n"
        "\treturn b.graph([gen])\n"
        "end\n");
    arena = freya_arena_new();
    freya_diag_init(&diags);
    TEST_ASSERT_TRUE(freya_generate_declared_project(
        arena, &graph, FREYA_BUILD_BACKEND_BAZEL, "", &diags,
        &project));
    {
        const char *build_bazel =
            project_file(&project, "BUILD.bazel");
        TEST_ASSERT_NOT_NULL(build_bazel);
        TEST_ASSERT_NOT_NULL(strstr(build_bazel, "genrule("));
        TEST_ASSERT_NOT_NULL(
            strstr(build_bazel, "\"generated/out.txt\""));
        TEST_ASSERT_NOT_NULL(
            strstr(build_bazel, "$(BINDIR)/generated/out.txt"));
    }
    freya_cpp_project_free(&project);

    /* Retaining one target keeps its transitive
       dependencies and drops the rest; an unknown target
       is a diagnostic. */
    freya_declared_graph_free(&graph);
    graph = analyze_graph(
        "import std::build from std as build\n"
        "public function targets(b: build::Builder) -> "
        "build::Graph:\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tvar core: build::Target = b.freya_library("
        "\"core\", entry: \"lib/core.frey\")\n"
        "\tvar app: build::Target = b.freya_binary("
        "\"app\", entry: \"src/main.frey\", deps: [\":core\"])\n"
        "\tvar other: build::Target = b.freya_library("
        "\"other\", entry: \"lib/core.frey\")\n"
        "\treturn b.graph([core, app, other])\n"
        "end\n");
    freya_diag_init(&diags);
    TEST_ASSERT_EQUAL_INT(1, freya_declared_graph_retain(
                                 arena, &graph, "missing",
                                 &diags));
    TEST_ASSERT_TRUE(freya_diag_has_errors(&diags));
    freya_diag_init(&diags);
    TEST_ASSERT_EQUAL_INT(0, freya_declared_graph_retain(
                                 arena, &graph, "app", &diags));
    TEST_ASSERT_EQUAL_INT(2, (int)graph.target_count);
    TEST_ASSERT_NOT_NULL(
        freya_declared_graph_find(&graph, "core"));
    TEST_ASSERT_NULL(freya_declared_graph_find(&graph, "other"));
    freya_arena_free(arena);
    freya_declared_graph_free(&graph);
}
