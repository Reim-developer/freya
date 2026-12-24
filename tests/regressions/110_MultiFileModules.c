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
#include "freya/checker.h"
#include "freya/core.h"
#include "freya/loader.h"

/* Regression: a module declaration names its files as a
   list, and several files form one module. Declarations
   merge across the files, private names are module-private
   across them and rejected from other modules, and a name
   defined in two files is an error naming both. One file
   belongs to one module, and an empty files list declares
   nothing. */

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
} LoadResult;

static LoadResult load_main(const char *source) {
    LoadResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    write_file("src/main.frey", source);
    snprintf(path, sizeof path, "%s/src/main.frey", work_dir);
    freya_diag_init(&diags);
    result.status =
        freya_load_program(arena, path, &program, &diags);
    if (result.status == 0) {
        freya_check(arena, &program, &diags);
        result.status = freya_diag_has_errors(&diags) ? 1 : 0;
    }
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

static void expect_ok(const char *source) {
    LoadResult result = load_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
}

static void expect_error(const char *source, const char *needle) {
    LoadResult result = load_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

static void write_build(const char *tree) {
    char text[2048];
    snprintf(text, sizeof text,
             "import std::build from std as build\n"
             "public function targets(b: build::Builder) -> "
             "build::Graph:\n"
             "%s"
             "\tvar app: build::Target = b.freya_binary("
             "\"app\", entry: \"src/main.frey\")\n"
             "\treturn b.graph([app])\n"
             "end\n",
             tree);
    write_file("build.frey", text);
}

void test_regression_110_multi_file_modules(void) {
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-110-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    make_dir("src");
    make_dir("lib");
    make_dir("lib/core");
    make_dir("lib/core/net");
    write_build(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: "
        "[\"lib/core/net/tcp.frey\", "
        "\"lib/core/net/http.frey\"])\n");
    write_file("lib/core.frey",
               "public const ANSWER: int = 42\n");
    write_file("lib/core/net/tcp.frey",
               "private function base() -> int:\n"
               "\treturn 200\n"
               "end\n"
               "public function tcp_status() -> int:\n"
               "\treturn base()\n"
               "end\n");
    write_file("lib/core/net/http.frey",
               "public function status() -> int:\n"
               "\treturn base() + tcp_status() - 199\n"
               "end\n");

    /* Cross-file calls, public and private, inside one
       module: http.frey calls the private base and the
       public tcp_status declared in tcp.frey. */
    expect_ok("import core::net from core as net\n"
              "private function main() -> void:\n"
              "\tprint(net::status() + net::tcp_status())\n"
              "end\n");

    /* The same import written in both files binds once. */
    write_file("lib/core/net/http.frey",
               "import std::strings from std as strings\n"
               "public function status() -> int:\n"
               "\treturn base() + len(strings::capitalize(\"x\"))\n"
               "end\n");
    write_file("lib/core/net/tcp.frey",
               "import std::strings from std as strings\n"
               "private function base() -> int:\n"
               "\treturn 200 + len(strings::capitalize(\"y\")) - 1\n"
               "end\n"
               "public function tcp_status() -> int:\n"
               "\treturn base()\n"
               "end\n");
    expect_ok("import core::net from core as net\n"
              "private function main() -> void:\n"
              "\tprint(net::status())\n"
              "end\n");

    /* Private is module-private: another module naming the
       private declaration is rejected. */
    expect_error("import core::net from core as net\n"
                 "private function main() -> void:\n"
                 "\tprint(net::base())\n"
                 "end\n",
                 "private");

    /* A public name defined in two files of one module is
       an error naming both files. */
    write_file("lib/core/net/http.frey",
               "public function tcp_status() -> int:\n"
               "\treturn 500\n"
               "end\n");
    expect_error("import core::net from core as net\n"
                 "private function main() -> void:\n"
                 "\tprint(net::tcp_status())\n"
                 "end\n",
                 "function 'tcp_status' is defined in both");
    {
        LoadResult result = load_main(
            "import core::net from core as net\n"
            "private function main() -> void:\n"
            "\tprint(net::tcp_status())\n"
            "end\n");
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "tcp.frey"),
            result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "http.frey"),
            result.diagnostics);
    }

    /* A private name defined in two files is the same
       error. */
    write_file("lib/core/net/http.frey",
               "private function base() -> int:\n"
               "\treturn 500\n"
               "end\n"
               "public function status() -> int:\n"
               "\treturn base()\n"
               "end\n");
    expect_error("import core::net from core as net\n"
                 "private function main() -> void:\n"
                 "\tprint(net::status())\n"
                 "end\n",
                 "function 'base' is defined in both");

    /* One file belongs to one module. */
    write_file("lib/core/net/http.frey",
               "public function status() -> int:\n"
               "\treturn base()\n"
               "end\n");
    write_build(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: "
        "[\"lib/core/net/tcp.frey\", "
        "\"lib/core/net/http.frey\"])\n"
        "\tb.module(\"core::again\", files: "
        "[\"lib/core/net/http.frey\"])\n");
    expect_error("import core::net from core as net\n"
                 "private function main() -> void:\n"
                 "\tprint(net::status())\n"
                 "end\n",
                 "one file belongs to one module");

    /* An empty files list declares nothing. */
    write_build(
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.public_module(\"core::net\", files: [])\n");
    expect_error("import core::net from core as net\n"
                 "private function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "declares no files");
}
