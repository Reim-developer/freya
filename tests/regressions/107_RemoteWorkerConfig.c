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

/* Regression: the remote execution worker is declared
   configuration with teeth, like the remote cache. The
   graph records the explicit host:port address and the
   auth environment variable name (never a token
   value); hostile declarations (a URL, userinfo, a
   missing or out-of-range port, whitespace, an invalid
   auth variable name, an auth variable with no
   address) are analysis diagnostics, and the shared
   validator rejects the same shapes for the CLI.
   Dispatch, fallback, and hostile-response handling
   are covered end to end with a real worker process. */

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

void test_regression_107_remote_worker_config(void) {
    long pid;
    FreyaDeclaredGraph graph;
    FreyaDeclaredGraph clone;
    char error[256];
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-105-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    write_file("main.frey",
               "private function main() -> void:\n\tprint(1)\nend\n");

    /* Default: no worker is declared, so none is ever
       contacted. */
    TEST_ASSERT_EQUAL_INT(0, analyze(graph_with_config(""),
                                     &graph));
    TEST_ASSERT_NULL(graph.remote_worker_address);
    TEST_ASSERT_NULL(graph.remote_worker_auth_env);
    freya_declared_graph_free(&graph);

    /* Explicit declaration, cloned like the daemon's
       prepared graph. */
    TEST_ASSERT_EQUAL_INT(
        0, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"worker.example.com:4711\", "
                       "auth_env: \"FREYA_WORKER_TOKEN\")\n"),
                   &graph));
    TEST_ASSERT_EQUAL_STRING("worker.example.com:4711",
                             graph.remote_worker_address);
    TEST_ASSERT_EQUAL_STRING("FREYA_WORKER_TOKEN",
                             graph.remote_worker_auth_env);
    freya_declared_graph_clone(&graph, &clone);
    TEST_ASSERT_EQUAL_STRING("worker.example.com:4711",
                             clone.remote_worker_address);
    TEST_ASSERT_EQUAL_STRING("FREYA_WORKER_TOKEN",
                             clone.remote_worker_auth_env);
    freya_declared_graph_free(&clone);
    freya_declared_graph_free(&graph);

    /* Bracketed IPv6 without a token. */
    TEST_ASSERT_EQUAL_INT(
        0, analyze(graph_with_config(
                       "\tb.set_remote_worker(\"[::1]:4711\")\n"),
                   &graph));
    TEST_ASSERT_EQUAL_STRING("[::1]:4711",
                             graph.remote_worker_address);
    TEST_ASSERT_NULL(graph.remote_worker_auth_env);
    freya_declared_graph_free(&graph);

    /* Hostile declarations are diagnostics. */
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"https://worker.example.com:4711\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"user:secret@worker.example.com:4711\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"worker.example.com\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"worker.example.com:0\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"worker.example.com:65536\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);
    TEST_ASSERT_EQUAL_INT(
        1, analyze(graph_with_config(
                       "\tb.set_remote_worker("
                       "\"worker.example.com:4711\", "
                       "auth_env: \"9BAD-NAME\")\n"),
                   &graph));
    freya_declared_graph_free(&graph);

    /* The shared validator, as the CLI uses it. */
    TEST_ASSERT_TRUE(freya_remote_worker_validate(
        NULL, NULL, error, sizeof error));
    TEST_ASSERT_TRUE(freya_remote_worker_validate(
        "127.0.0.1:4711", "TOKEN", error, sizeof error));
    TEST_ASSERT_TRUE(freya_remote_worker_validate(
        "[2001:db8::1]:4711", NULL, error, sizeof error));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        NULL, "TOKEN", error, sizeof error));
    TEST_ASSERT_NOT_NULL(strstr(error, "without a"));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        "worker.example.com:port", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        "worker.example.com:4711/path", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        "worker example.com:4711", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        ":4711", NULL, error, sizeof error));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        "worker..example.com:4711", NULL, error,
        sizeof error));
    TEST_ASSERT_FALSE(freya_remote_worker_validate(
        "::1:4711", NULL, error, sizeof error));
}
