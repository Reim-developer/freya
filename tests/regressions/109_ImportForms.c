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

/* Regression: the three import forms bind exactly what they
   write. A full-path import binds no short name, an as
   import binds the alias, and uses binds one declaration
   directly without binding its module. A string import is a
   plain error, and an unknown crate, module, or uses
   declaration is diagnosed by its crate-qualified path. */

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
    if (needle != NULL) {
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, needle),
            result.diagnostics);
    }
    TEST_ASSERT_NULL_MESSAGE(
        strstr(result.diagnostics, "write 'import"),
        result.diagnostics);
}

void test_regression_109_import_forms(void) {
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-109-%ld-%ld", pid,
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
    write_file("build.frey",
               "import std::build from std as build\n"
               "public function targets(b: build::Builder) -> "
               "build::Graph:\n"
               "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
               "\tb.public_module(\"core::net\", files: ["
               "\"lib/core/net.frey\"])\n"
               "\tb.public_module(\"core::net::http\", files: ["
               "\"lib/core/net/http.frey\"])\n"
               "\tvar app: build::Target = b.freya_binary("
               "\"app\", entry: \"src/main.frey\", "
               "srcs: [\"lib/core.frey\", \"lib/core/net.frey\", "
               "\"lib/core/net/http.frey\"])\n"
               "\treturn b.graph([app])\n"
               "end\n");
    write_file("lib/core.frey",
               "public const ANSWER: int = 42\n"
               "public function answer() -> int:\n"
               "\treturn ANSWER\n"
               "end\n");
    write_file("lib/core/net.frey",
               "public const NET: int = 7\n");
    write_file("lib/core/net/http.frey",
               "public function status() -> int:\n"
               "\treturn 200\n"
               "end\n");

    /* Full path: access is core::net::http::status, and no
       short name is bound. */
    expect_ok("import core::net::http from core\n"
              "private function main() -> void:\n"
              "\tprint(core::net::http::status())\n"
              "end\n");
    expect_error("import core::net::http from core\n"
                 "private function main() -> void:\n"
                 "\tprint(http::status())\n"
                 "end\n",
                 NULL);
    /* The crate prefix may be omitted where from repeats it. */
    expect_ok("import net::http from core\n"
              "private function main() -> void:\n"
              "\tprint(core::net::http::status())\n"
              "end\n");

    /* Alias: access is http::status. */
    expect_ok("import core::net::http from core as http\n"
              "private function main() -> void:\n"
              "\tprint(http::status())\n"
              "end\n");

    /* Uses: one declaration bound directly, from a submodule
       and from a crate root; the module stays unbound. */
    expect_ok("uses status from core::net::http\n"
              "uses ANSWER from core\n"
              "private function main() -> void:\n"
              "\tprint(status() + ANSWER)\n"
              "end\n");
    expect_error("uses status from core::net::http\n"
                 "private function main() -> void:\n"
                 "\tprint(http::status())\n"
                 "end\n",
                 NULL);

    /* Plain errors, named by crate-qualified path. */
    expect_error("import \"core/net/http\" as http\n"
                 "private function main() -> void:\n"
                 "\tprint(http::status())\n"
                 "end\n",
                 "a string is not an import path");
    expect_error("import nope from nope\n"
                 "private function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "unknown crate 'nope'");
    expect_error("import core::nope from core\n"
                 "private function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "module 'core::nope' is not in the declared "
                 "module tree");
    expect_error("uses nope from core::net::http\n"
                 "private function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "module 'core::net::http' has no declaration "
                 "'nope'");
}
