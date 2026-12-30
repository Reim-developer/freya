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
#include "../test_util.h"

/* Regression: a string import reached a module by relative
   path, bypassing the module tree declared in build.frey.
   Imports name a crate and a module in its declared tree
   only: a string is a plain error with no suggested
   spelling, whether it names a declared module, a private
   module, or a file no declaration names. The declared
   import loads; an undeclared crate is unknown even when
   its file sits in the project. */

static char work_dir[256];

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
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(1)\n"
             "END FUNCTION main\n",
             import_line);
    test_write_file_in(work_dir, "src/main.frey", source);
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
    test_make_dir_in(work_dir, "src");
    test_make_dir_in(work_dir, "lib");
    test_make_dir_in(work_dir, "lib/core");
    test_write_file_in(work_dir, "build.frey",
               "FROM std IMPORT build\n"
               "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
               "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
               "\tb.public_module(\"core::net\", files: ARRAY \"lib/core/net.frey\" END)\n"
               "\tb.module(\"core::helper\", files: ARRAY \"lib/core/helper.frey\" END)\n"
               "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
               "\tRETURN b.graph(ARRAY app END)\n"
               "END FUNCTION targets\n");
    test_write_file_in(work_dir, "lib/core.frey",
               "PUBLIC FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 42\n"
               "END FUNCTION answer\n");
    test_write_file_in(work_dir, "lib/core/net.frey",
               "PUBLIC IMMUTABLE VALUE CONSTANT NET: integer = 7\n");
    test_write_file_in(work_dir, "lib/core/helper.frey",
               "PUBLIC FUNCTION bonus() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 1\n"
               "END FUNCTION bonus\n");
    test_write_file_in(work_dir, "lib/util.frey",
               "PUBLIC FUNCTION util() RETURNS IMMUTABLE VALUE integer:\n"
               "\tRETURN 3\n"
               "END FUNCTION util\n");

    /* Every string spelling is the same plain error: a
       parent-relative path to the declared crate root, to a
       declared submodule, with dot components and a written
       extension, to a private module, and to a file no
       declaration names. */
    expect_string_import_rejected(
        "FROM \"../lib\" IMPORT core\n");
    expect_string_import_rejected(
        "FROM \"../lib/core\" IMPORT net\n");
    expect_string_import_rejected(
        "FROM \"./../lib\" IMPORT core\n");
    expect_string_import_rejected(
        "FROM \"../lib/core\" IMPORT helper\n");
    expect_string_import_rejected(
        "FROM \"../lib\" IMPORT util\n");

    /* The declared import loads, root and submodule. */
    test_write_file_in(work_dir, "src/main.frey",
               "FROM core IMPORT core\n"
               "FROM core IMPORT net\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(core::answer() + net::NET)\n"
               "END FUNCTION main\n");
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);

    /* A private module stays private through the declared
       import from outside its crate. */
    test_write_file_in(work_dir, "src/main.frey",
               "FROM core IMPORT helper\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(helper::bonus())\n"
               "END FUNCTION main\n");
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "module 'core::helper' is "
                                   "private"),
        result.diagnostics);

    /* A file no declaration names is not a crate, however
       it is laid out in the project. */
    test_write_file_in(work_dir, "src/main.frey",
               "FROM util IMPORT util\n"
               "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
               "\tprint(util::util())\n"
               "END FUNCTION main\n");
    result = load_entry("src/main.frey");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "unknown crate 'util'"),
        result.diagnostics);
}
