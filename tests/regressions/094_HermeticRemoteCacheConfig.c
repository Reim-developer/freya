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

/* Regression: hermetic mode and the remote cache are
   declared configuration with teeth. The graph records
   the hermetic default, an explicit opt-out, and the
   remote cache URL plus auth environment variable name
   (never a token value); hostile declarations (userinfo
   credentials in the URL, a non-HTTP scheme, a query
   string, an invalid auth variable name) are analysis
   diagnostics, and the shared validator rejects the
   same shapes for the CLI. Execution-side enforcement
   (sandbox, strict deps, verified remote restore) is
   covered end to end with the real binary. */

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

static int analyze(const char *source, FreyaDeclaredGraph *graph) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    char path[512];
    int status;
    write_file("build.frey", source);
    snprintf(path, sizeof path, "%s/build.frey", work_dir);
    freya_diag_init(&diags);
    status = freya_analyze_build_file(arena, path, graph, &diags);
    freya_arena_free(arena);
    return status;
}

static const char *graph_with_config(const char *config) {
    static char source[2048];
    snprintf(source, sizeof source,
             "import std::build from std as build\n"
             "public function targets(b: build::Builder) -> "
             "build::Graph:\n"
             "\tb.set_backend(build::Backend::Native)\n"
             "%s"
             "\tvar app: build::Target = b.freya_binary("
             "\"app\", entry: \"main.frey\")\n"
             "\treturn b.graph([app])\n"
             "end\n",
             config);
    return source;
}

void test_regression_094_hermetic_remote_cache_config(void) {
    long pid;
    FreyaDeclaredGraph graph;
    char error[256];
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-094-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    write_file("main.frey",
               "private function main() -> void:\n\tprint(1)\nend\n");

    /* Defaults: hermetic on, no remote cache. */
    TEST_ASSERT_EQUAL_INT(0, analyze(graph_with_config(""),
                                     &graph));
    TEST_ASSERT_TRUE(graph.hermetic);
    TEST_ASSERT_NULL(graph.remote_cache_url);
    TEST_ASSERT_NULL(graph.remote_cache_auth_env);
    freya_declared_graph_free(&graph);

    /* Explicit opt-out and remote cache declaration. */
    TEST_ASSERT_EQUAL_INT(
        0, analyze(graph_with_config(
                       "\tb.set_hermetic(false)\n"
                       "\tb.set_remote_cache("
                       "\"https://cache.example.com/base/\", "
                       "auth_env: \"FREYA_CACHE_TOKEN\")\n"),
                   &graph));
    TEST_ASSERT_FALSE(graph.hermetic);
    TEST_ASSERT_EQUAL_STRING("https://cache.example.com/base/",
                             graph.remote_cache_url);
    TEST_ASSERT_EQUAL_STRING("FREYA_CACHE_TOKEN",
                             graph.remote_cache_auth_env);
    freya_declared_graph_free(&graph);

    /* Hostile declarations are diagnostics. */
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_cache("
                       "\"https://user:secret@cache."
                       "example.com\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_cache("
                       "\"ftp://cache.example.com\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_cache("
                       "\"https://cache.example.com?x=1\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_cache("
                       "\"https://cache.example.com\", "
                       "auth_env: \"9BAD-NAME\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);

    /* The shared validator, as the CLI uses it. */
    TEST_ASSERT_TRUE(freya_remote_cache_validate(
        NULL, NULL, error, sizeof error));
    TEST_ASSERT_TRUE(freya_remote_cache_validate(
        "http://127.0.0.1:8080", "TOKEN", error,
        sizeof error));
    TEST_ASSERT_TRUE(freya_remote_cache_validate(
        "https://[::1]:8443/cache", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_cache_validate(
        NULL, "TOKEN", error, sizeof error));
    TEST_ASSERT_NOT_NULL(strstr(error, "without a"));
    TEST_ASSERT_FALSE(freya_remote_cache_validate(
        "https://cache.example.com:port", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_cache_validate(
        "https://cache.example.com/a b", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_cache_validate(
        "cache.example.com", NULL, error, sizeof error));
}
