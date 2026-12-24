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

/* Regression: set_daemon(true) and set_cache_dir are real
   configuration, not diagnostics, and the daemon's
   prepared-graph cache is sound. The analyzed graph carries
   both declarations; a clone is independent of the cached
   original (overrides and retention mutate clones); the
   fingerprint is stable while inputs are unchanged and
   changes when the entry module or the build file changes,
   so a cached graph is never served stale. */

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

void test_regression_087_build_daemon_graph_cache(void) {
    long pid;
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaDeclaredGraph graph;
    FreyaDeclaredGraph clone;
    char path[512];
    char *fingerprint;
    char *again;
    char *changed;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-087-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    make_dir("src");
    write_file("src/main.frey",
               "private function main() -> void:\n"
               "\tprint(1)\n"
               "end\n");
    write_file("build.frey",
               "import std::build from std as build\n"
               "public function targets(b: build::Builder) -> "
               "build::Graph:\n"
               "\tb.set_backend(build::Backend::Native)\n"
               "\tb.set_cache_dir(\"shared-cache\")\n"
               "\tb.set_daemon(true)\n"
               "\tvar app: build::Target = "
               "b.freya_binary(\"app\", "
               "entry: \"src/main.frey\")\n"
               "\treturn b.graph([app])\n"
               "end\n");
    snprintf(path, sizeof path, "%s/build.frey", work_dir);
    arena = freya_arena_new();
    freya_diag_init(&diags);
    TEST_ASSERT_EQUAL_INT(
        0, freya_analyze_build_file(arena, path, &graph, &diags));
    TEST_ASSERT_TRUE(graph.daemon);
    TEST_ASSERT_NOT_NULL(graph.cache_dir);
    TEST_ASSERT_EQUAL_STRING("shared-cache", graph.cache_dir);
    TEST_ASSERT_EQUAL_INT(
        0, freya_declared_graph_prepare(arena, &graph, &diags));

    /* The clone carries the same declarations and is
       independent: mutating it leaves the cached graph
       untouched. */
    freya_declared_graph_clone(&graph, &clone);
    TEST_ASSERT_TRUE(clone.daemon);
    TEST_ASSERT_EQUAL_STRING("shared-cache", clone.cache_dir);
    TEST_ASSERT_EQUAL_INT(1, (int)clone.target_count);
    TEST_ASSERT_EQUAL_STRING("app", clone.targets[0].name);
    clone.targets[0].profile = FREYA_BUILD_PROFILE_DEBUG;
    clone.daemon = 0;
    free(clone.cache_dir);
    clone.cache_dir = NULL;
    TEST_ASSERT_TRUE(graph.daemon);
    TEST_ASSERT_NOT_NULL(graph.cache_dir);
    TEST_ASSERT_EQUAL_INT(FREYA_BUILD_PROFILE_RELEASE,
                          graph.targets[0].profile);
    freya_declared_graph_free(&clone);

    /* Fingerprint: stable, then changed by a source edit,
       then changed again by a build-file edit. */
    fingerprint = freya_declared_graph_fingerprint(&graph);
    again = freya_declared_graph_fingerprint(&graph);
    TEST_ASSERT_NOT_NULL(fingerprint);
    TEST_ASSERT_EQUAL_STRING(fingerprint, again);
    free(again);
    write_file("src/main.frey",
               "private function main() -> void:\n"
               "\tprint(2)\n"
               "end\n");
    changed = freya_declared_graph_fingerprint(&graph);
    TEST_ASSERT_TRUE(strcmp(fingerprint, changed) != 0);
    free(fingerprint);
    fingerprint = changed;
    write_file("build.frey",
               "import std::build from std as build\n"
               "public function targets(b: build::Builder) -> "
               "build::Graph:\n"
               "\tb.set_backend(build::Backend::Native)\n"
               "\tb.set_daemon(true)\n"
               "\tvar app: build::Target = "
               "b.freya_binary(\"app\", "
               "entry: \"src/main.frey\")\n"
               "\treturn b.graph([app])\n"
               "end\n");
    changed = freya_declared_graph_fingerprint(&graph);
    TEST_ASSERT_TRUE(strcmp(fingerprint, changed) != 0);
    free(fingerprint);
    free(changed);
    freya_declared_graph_free(&graph);
    freya_arena_free(arena);
}
