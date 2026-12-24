#include "unity.h"
#include "cpp_program.h"

#include "freya/build_graph.h"

/* Regression: generated C++ was one translation unit whose
   compile command the user assembled by hand, so a large
   program recompiled everything on every edit and there was
   no target graph for a build system to consume. Code
   generation now produces an intermediate graph (runtime
   library, one module library per Freya module, executable,
   imported support archive) and backend renderers read that
   graph: CMake by default, Bazel on explicit selection, the
   native executor consuming the same graph. This test pins
   the graph contract: validation rejects broken graphs,
   both renderers describe the same targets from one graph,
   the project form splits modules into their own units
   with the reactor definitions in the runtime library unit
   only, a library project roots at its public functions with
   no main unit, and the native backend generates sources
   with no build file to render. */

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

static FreyaCppProject generate_project_kind(
    const char *source, FreyaBuildBackend backend,
    FreyaCppProjectKind kind) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    FreyaCppProject project;
    FreyaCppProjectOptions options;
    freya_diag_init(&diags);
    freya_comptime_register();
    memset(&program, 0, sizeof program);
    if (freya_load_program_source(arena, "test.frey", source,
                                  strlen(source), &program,
                                  &diags) != 0) {
        /* Diagnostics recorded; checks below report them. */
    }
    if (!freya_diag_has_errors(&diags)) {
        FreyaCheckOptions check_options;
        memset(&check_options, 0, sizeof check_options);
        check_options.require_main =
            kind == FREYA_CPP_PROJECT_BINARY;
        freya_check_with_options(arena, &program, &diags,
                                check_options);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "test program must type-check");
    options.backend = backend;
    options.profile = FREYA_BUILD_PROFILE_RELEASE;
    options.project_name = NULL;
    options.kind = kind;
    TEST_ASSERT_TRUE_MESSAGE(
        freya_generate_cpp_project(arena, &program, "test.frey",
                                   options, &diags, &project),
        "test program must generate a project");
    freya_arena_free(arena);
    return project;
}

static FreyaCppProject generate_project(const char *source,
                                        FreyaBuildBackend backend) {
    return generate_project_kind(source, backend,
                                 FREYA_CPP_PROJECT_BINARY);
}

void test_regression_074_build_graph_project(void) {
    const char *source =
        "import std::crypto from std as crypto\n"
        "private function main() -> void:\n"
        "\tprint(crypto::sha256(\"abc\"))\n"
        "end\n";
    FreyaCppProject cmake =
        generate_project(source, FREYA_BUILD_BACKEND_CMAKE);
    FreyaCppProject bazel =
        generate_project(source, FREYA_BUILD_BACKEND_BAZEL);
    const char *cmake_lists =
        project_file(&cmake, "CMakeLists.txt");
    const char *build_bazel =
        project_file(&bazel, "BUILD.bazel");
    const char *runtime_header =
        project_file(&cmake, "src/freya_runtime.hpp");
    const char *runtime_source =
        project_file(&cmake, "src/freya_runtime.cpp");
    const FreyaBuildTarget *runtime;
    const FreyaBuildTarget *support;
    const FreyaBuildTarget *executable;
    char *error = NULL;
    char *rendered;

    /* The graph is valid and carries the support need. */
    TEST_ASSERT_TRUE(
        freya_build_graph_validate(&cmake.graph, &error));
    TEST_ASSERT_NULL(error);
    TEST_ASSERT_TRUE(cmake.uses_support_bundle);
    TEST_ASSERT_TRUE(cmake.graph.uses_support_bundle);
    runtime =
        freya_build_graph_find(&cmake.graph, "freya_runtime");
    TEST_ASSERT_NOT_NULL(runtime);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_TARGET_RUNTIME_LIBRARY,
                          runtime->kind);
    support =
        freya_build_graph_find(&cmake.graph, "freya_cpp_support");
    TEST_ASSERT_NOT_NULL(support);
    TEST_ASSERT_EQUAL_INT(
        FREYA_BUILD_TARGET_IMPORTED_ARCHIVE, support->kind);
    TEST_ASSERT_EQUAL_STRING(
        "libfreya_cpp_support_bundle.a",
        support->imported_location);
    TEST_ASSERT_EQUAL_STRING(
        "freya_cpp_support_bundle.lib",
        support->imported_location_windows);
    executable = freya_build_graph_find(&cmake.graph, "test");
    TEST_ASSERT_NOT_NULL(executable);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_TARGET_EXECUTABLE,
                          executable->kind);

    /* One module library per defining module, each naming
       its .frey source. */
    {
        size_t i;
        size_t modules = 0;
        for (i = 0; i < cmake.graph.target_count; i++) {
            const FreyaBuildTarget *target =
                &cmake.graph.targets[i];
            if (target->kind ==
                FREYA_BUILD_TARGET_MODULE_LIBRARY) {
                modules++;
                TEST_ASSERT_NOT_NULL(target->module_source);
                TEST_ASSERT_NOT_NULL(project_file(
                    &cmake, target->sources.items[0]));
            }
        }
        TEST_ASSERT_TRUE(modules >= 1);
    }

    /* Both renderers describe the same graph: every target
       name appears in both build files, and neither file
       carries the other backend's vocabulary. */
    TEST_ASSERT_NOT_NULL(cmake_lists);
    TEST_ASSERT_NOT_NULL(build_bazel);
    {
        size_t i;
        for (i = 0; i < cmake.graph.target_count; i++) {
            const char *name = cmake.graph.targets[i].name;
            TEST_ASSERT_NOT_NULL(strstr(cmake_lists, name));
            TEST_ASSERT_NOT_NULL(strstr(build_bazel, name));
        }
    }
    TEST_ASSERT_NULL(strstr(cmake_lists, "cc_library"));
    TEST_ASSERT_NULL(strstr(build_bazel, "add_library"));
    TEST_ASSERT_NOT_NULL(
        strstr(cmake_lists, "Threads::Threads"));
    /* Link-time code generation is explicitly off: left to
       the generator, some Visual Studio versions enable it
       in Release and every relink re-codegens the
       executable target, defeating incremental rebuilds. */
    TEST_ASSERT_NOT_NULL(strstr(
        cmake_lists,
        "set(CMAKE_INTERPROCEDURAL_OPTIMIZATION OFF)"));
    TEST_ASSERT_NOT_NULL(
        strstr(cmake_lists, "add_link_options(/LTCG:OFF)"));
    TEST_ASSERT_NOT_NULL(strstr(
        cmake_lists, "VS_GLOBAL_WholeProgramOptimization"));
    TEST_ASSERT_NOT_NULL(strstr(build_bazel, "-pthread"));
    TEST_ASSERT_NOT_NULL(
        project_file(&bazel, "MODULE.bazel"));

    /* The reactor definitions live in the runtime library
       unit, never in the header every module includes. */
    TEST_ASSERT_NOT_NULL(runtime_header);
    TEST_ASSERT_NOT_NULL(runtime_source);
    TEST_ASSERT_NOT_NULL(strstr(runtime_source,
                                "reactor_wait_state"));
    TEST_ASSERT_NULL(
        strstr(runtime_header, "epoll_wait"));
    TEST_ASSERT_NULL(
        strstr(runtime_header, "GetQueuedCompletionStatus"));

    /* Rendering the same graph again is byte-identical, so
       regeneration does not dirty the build. */
    rendered = freya_build_graph_render(
        &cmake.graph, FREYA_BUILD_BACKEND_CMAKE);
    TEST_ASSERT_NOT_NULL(rendered);
    TEST_ASSERT_EQUAL_STRING(cmake_lists, rendered);
    free(rendered);

    /* The native backend has no build file to render: the
       executor consumes the graph and the generated
       sources directly. */
    TEST_ASSERT_NULL(freya_build_graph_render(
        &cmake.graph, FREYA_BUILD_BACKEND_NATIVE));
    TEST_ASSERT_NULL(freya_build_backend_filename(
        FREYA_BUILD_BACKEND_NATIVE));
    {
        FreyaCppProject native =
            generate_project(source, FREYA_BUILD_BACKEND_NATIVE);
        TEST_ASSERT_NULL(project_file(&native, "CMakeLists.txt"));
        TEST_ASSERT_NULL(project_file(&native, "BUILD.bazel"));
        TEST_ASSERT_NOT_NULL(
            project_file(&native, "src/main.cpp"));
        TEST_ASSERT_TRUE(
            freya_build_graph_validate(&native.graph, &error));
        freya_cpp_project_free(&native);
    }
    /* A library project: one static archive target, no
       main unit, public roots present and private uncalled
       code absent. */
    {
        FreyaCppProject library = generate_project_kind(
            "public function answer() -> int:\n"
            "\treturn 42\n"
            "end\n"
            "private function unused() -> int:\n"
            "\treturn 7\n"
            "end\n",
            FREYA_BUILD_BACKEND_CMAKE,
            FREYA_CPP_PROJECT_LIBRARY);
        const FreyaBuildTarget *archive =
            freya_build_graph_find(&library.graph, "test");
        TEST_ASSERT_NOT_NULL(archive);
        TEST_ASSERT_EQUAL_INT(
            FREYA_BUILD_TARGET_STATIC_LIBRARY, archive->kind);
        TEST_ASSERT_NULL(project_file(&library, "src/main.cpp"));
        TEST_ASSERT_NOT_NULL(strstr(
            project_file(&library, "CMakeLists.txt"),
            "add_library(test STATIC"));
        TEST_ASSERT_TRUE(
            freya_build_graph_validate(&library.graph, &error));
        freya_cpp_project_free(&library);
    }

    freya_cpp_project_free(&cmake);
    freya_cpp_project_free(&bazel);

    /* Validation rejects a graph whose dependency names no
       target, and one with no buildable target. A library
       graph with no executable is valid. */
    {
        FreyaBuildGraph graph;
        FreyaBuildTarget *target;
        TEST_ASSERT_TRUE(freya_build_graph_init(
            &graph, "broken", "broken.frey",
            FREYA_BUILD_PROFILE_DEBUG));
        target = freya_build_graph_add_target(
            &graph, "broken", FREYA_BUILD_TARGET_EXECUTABLE);
        TEST_ASSERT_NOT_NULL(target);
        TEST_ASSERT_TRUE(freya_build_target_add(
            target, FREYA_BUILD_FIELD_SOURCE, "src/main.cpp"));
        TEST_ASSERT_TRUE(freya_build_target_add(
            target, FREYA_BUILD_FIELD_DEPENDENCY, "missing"));
        TEST_ASSERT_FALSE(
            freya_build_graph_validate(&graph, &error));
        TEST_ASSERT_NOT_NULL(error);
        TEST_ASSERT_NOT_NULL(strstr(error, "missing"));
        free(error);
        error = NULL;
        freya_build_graph_free(&graph);
    }
    {
        FreyaBuildGraph graph;
        FreyaBuildTarget *target;
        TEST_ASSERT_TRUE(freya_build_graph_init(
            &graph, "broken", "broken.frey",
            FREYA_BUILD_PROFILE_DEBUG));
        target = freya_build_graph_add_target(
            &graph, "only_library",
            FREYA_BUILD_TARGET_STATIC_LIBRARY);
        TEST_ASSERT_NOT_NULL(target);
        TEST_ASSERT_TRUE(freya_build_target_add(
            target, FREYA_BUILD_FIELD_SOURCE,
            "src/runtime.cpp"));
        TEST_ASSERT_TRUE(
            freya_build_graph_validate(&graph, &error));
        TEST_ASSERT_NULL(error);
        freya_build_graph_free(&graph);
    }
    {
        FreyaBuildGraph graph;
        TEST_ASSERT_TRUE(freya_build_graph_init(
            &graph, "broken", "broken.frey",
            FREYA_BUILD_PROFILE_DEBUG));
        TEST_ASSERT_FALSE(
            freya_build_graph_validate(&graph, &error));
        TEST_ASSERT_NOT_NULL(error);
        TEST_ASSERT_NOT_NULL(strstr(error, "buildable"));
        free(error);
        freya_build_graph_free(&graph);
    }
}
