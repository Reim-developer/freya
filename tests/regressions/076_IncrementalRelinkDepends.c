#include "unity.h"
#include "cpp_program.h"

#include "freya/build_graph.h"

/* Regression: regenerating a C++ project after editing one
   module recompiled that module's unit on macOS ARM64 but
   skipped the relink, leaving a stale executable (the
   edited program printed the previous value). The changed
   generated file is stamped at the next whole second, so
   the compile triggers, but the object recompiled from it
   finishes in the same wall-clock second the previous
   executable was linked in; a build tool comparing
   timestamps at second granularity (the macOS make) sees
   that object as no newer than the executable. The CMake
   renderer now makes the executable's link rule depend on
   every generated source and header in the graph, and the
   runtime library's archive rule on its own, so both rules
   compare against the changed file's stamp, which is newer
   than every artifact built from its previous content.
   Object libraries have no link or archive rule and carry
   no such dependency. The Bazel rendering is unchanged:
   Bazel tracks content, not timestamps. */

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

static FreyaCppProject generate_project(const char *source,
                                        FreyaBuildBackend backend) {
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
        freya_check(arena, &program, &diags);
    }
    TEST_ASSERT_FALSE_MESSAGE(freya_diag_has_errors(&diags),
                              "test program must type-check");
    options.backend = backend;
    options.profile = FREYA_BUILD_PROFILE_RELEASE;
    options.project_name = NULL;
    options.kind = FREYA_CPP_PROJECT_BINARY;
    TEST_ASSERT_TRUE_MESSAGE(
        freya_generate_cpp_project(arena, &program, "test.frey",
                                   options, &diags, &project),
        "test program must generate a project");
    freya_arena_free(arena);
    return project;
}

/* Counts non-overlapping occurrences of needle. */
static size_t count_occurrences(const char *text,
                                const char *needle) {
    size_t count = 0;
    size_t length = strlen(needle);
    const char *at = text;
    while ((at = strstr(at, needle)) != NULL) {
        count++;
        at += length;
    }
    return count;
}

void test_regression_076_incremental_relink_depends(void) {
    const char *source =
        "private function square(x: int) -> int:\n"
        "\treturn x * x\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(square(9))\n"
        "end\n";
    FreyaCppProject cmake =
        generate_project(source, FREYA_BUILD_BACKEND_CMAKE);
    FreyaCppProject bazel =
        generate_project(source, FREYA_BUILD_BACKEND_BAZEL);
    const char *cmake_lists =
        project_file(&cmake, "CMakeLists.txt");
    const char *build_bazel =
        project_file(&bazel, "BUILD.bazel");
    size_t i;
    size_t expected = 0;

    TEST_ASSERT_NOT_NULL(cmake_lists);
    TEST_ASSERT_NOT_NULL(build_bazel);
    TEST_ASSERT_NULL(strstr(build_bazel, "LINK_DEPENDS"));

    /* Every generated source and header of every
       non-imported target is a link dependency of the
       executable, and the runtime library's own files are
       additionally archive dependencies of the runtime
       target. Module object libraries carry none. */
    for (i = 0; i < cmake.graph.target_count; i++) {
        const FreyaBuildTarget *target =
            &cmake.graph.targets[i];
        size_t j;
        if (target->kind ==
            FREYA_BUILD_TARGET_IMPORTED_ARCHIVE) {
            continue;
        }
        expected += target->sources.count + target->headers.count;
        if (target->kind ==
            FREYA_BUILD_TARGET_RUNTIME_LIBRARY) {
            expected +=
                target->sources.count + target->headers.count;
        }
        for (j = 0; j < target->sources.count; j++) {
            char needle[512];
            snprintf(needle, sizeof needle,
                     "LINK_DEPENDS "
                     "\"${CMAKE_CURRENT_SOURCE_DIR}/%s\")",
                     target->sources.items[j]);
            TEST_ASSERT_NOT_NULL_MESSAGE(
                strstr(cmake_lists, needle),
                "every generated source must be a link "
                "dependency");
        }
        for (j = 0; j < target->headers.count; j++) {
            char needle[512];
            snprintf(needle, sizeof needle,
                     "LINK_DEPENDS "
                     "\"${CMAKE_CURRENT_SOURCE_DIR}/%s\")",
                     target->headers.items[j]);
            TEST_ASSERT_NOT_NULL_MESSAGE(
                strstr(cmake_lists, needle),
                "every generated header must be a link "
                "dependency");
        }
        if (target->kind ==
            FREYA_BUILD_TARGET_MODULE_LIBRARY) {
            char needle[512];
            snprintf(needle, sizeof needle,
                     "set_property(TARGET %s APPEND PROPERTY "
                     "LINK_DEPENDS",
                     target->name);
            TEST_ASSERT_NULL_MESSAGE(
                strstr(cmake_lists, needle),
                "object libraries have no link rule to "
                "depend on sources");
        }
    }
    TEST_ASSERT_EQUAL_UINT(
        (unsigned)expected,
        (unsigned)count_occurrences(
            cmake_lists, "APPEND PROPERTY LINK_DEPENDS"));

    /* The runtime archive rule and the executable link rule
       each name the runtime source: two dependencies on the
       same file, one per rule. */
    TEST_ASSERT_EQUAL_UINT(
        2,
        (unsigned)count_occurrences(
            cmake_lists,
            "LINK_DEPENDS "
            "\"${CMAKE_CURRENT_SOURCE_DIR}/"
            "src/freya_runtime.cpp\")"));

    freya_cpp_project_free(&cmake);
    freya_cpp_project_free(&bazel);
}
