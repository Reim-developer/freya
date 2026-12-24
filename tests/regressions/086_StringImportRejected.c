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
#include "freya/core.h"
#include "freya/loader.h"

/* Regression: a string import reached a module by relative
   path, bypassing the module tree declared in build.frey.
   Imports name a crate and a module in its declared tree
   only: a string is a plain error with no suggested
   spelling, whether it names a declared module, a private
   module, or a file no declaration names. The declared
   import loads; an undeclared crate is unknown even when
   its file sits in the project. */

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

static LoadResult load_entry(const char *relative) {
    LoadResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    snprintf(path, sizeof path, "%s/%s", work_dir, relative);
    freya_diag_init(&diags);
    result.status =
        freya_load_program(arena, path, &program, &diags);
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

static void expect_string_import_rejected(
    const char *import_line) {
    LoadResult result;
    char source[512];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             "\tprint(1)\n"
             "end\n",
             import_line);
    write_file("src/main.frey", source);
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics,
               "a string is not an import path"),
        result.diagnostics);
    TEST_ASSERT_NULL_MESSAGE(
        strstr(result.diagnostics, "write 'import"),
        result.diagnostics);
}

void test_regression_086_string_import_rejected(void) {
    long pid;
    LoadResult result;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-086-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(work_dir, 0700));
#endif
    make_dir("src");
    make_dir("lib");
    make_dir("lib/core");
    write_file("build.frey",
               "import std::build from std as build\n"
               "public function targets(b: build::Builder) -> "
               "build::Graph:\n"
               "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
               "\tb.public_module(\"core::net\", files: ["
               "\"lib/core/net.frey\"])\n"
               "\tb.module(\"core::helper\", files: ["
               "\"lib/core/helper.frey\"])\n"
               "\tvar app: build::Target = b.freya_binary("
               "\"app\", entry: \"src/main.frey\")\n"
               "\treturn b.graph([app])\n"
               "end\n");
    write_file("lib/core.frey",
               "public function answer() -> int:\n"
               "\treturn 42\n"
               "end\n");
    write_file("lib/core/net.frey",
               "public const NET: int = 7\n");
    write_file("lib/core/helper.frey",
               "public function bonus() -> int:\n"
               "\treturn 1\n"
               "end\n");
    write_file("lib/util.frey",
               "public function util() -> int:\n"
               "\treturn 3\n"
               "end\n");

    /* Every string spelling is the same plain error: a
       parent-relative path to the declared crate root, to a
       declared submodule, with dot components and a written
       extension, to a private module, and to a file no
       declaration names. */
    expect_string_import_rejected(
        "import \"../lib/core\" as core\n");
    expect_string_import_rejected(
        "import \"../lib/core/net\" as net\n");
    expect_string_import_rejected(
        "import \"./../lib/core.frey\" as core\n");
    expect_string_import_rejected(
        "import \"../lib/core/helper\" as helper\n");
    expect_string_import_rejected(
        "import \"../lib/util\" as util\n");

    /* The declared import loads, root and submodule. */
    write_file("src/main.frey",
               "import core from core\n"
               "import core::net from core\n"
               "private function main() -> void:\n"
               "\tprint(core::answer() + core::net::NET)\n"
               "end\n");
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);

    /* A private module stays private through the declared
       import from outside its crate. */
    write_file("src/main.frey",
               "import core::helper from core as helper\n"
               "private function main() -> void:\n"
               "\tprint(helper::bonus())\n"
               "end\n");
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "module 'core::helper' is "
                                   "private"),
        result.diagnostics);

    /* A file no declaration names is not a crate, however
       it is laid out in the project. */
    write_file("src/main.frey",
               "import util from util\n"
               "private function main() -> void:\n"
               "\tprint(util::util())\n"
               "end\n");
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "unknown crate 'util'"),
        result.diagnostics);
}
