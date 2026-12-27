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
#include "../test_util.h"

/* Regression: the three import forms bind exactly what they
   write. A full-path import binds no short name, an as
   import binds the alias, and uses binds one declaration
   directly without binding its module. A string import is a
   plain error, and an unknown crate, module, or uses
   declaration is diagnosed by its crate-qualified path. */

static char work_dir[256];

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
    test_write_file_in(work_dir, "src/main.frey", source);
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

static void expect_load_error(const char *source, const char *needle) {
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
    test_make_dir_in(work_dir, "src");
    test_make_dir_in(work_dir, "lib");
    test_make_dir_in(work_dir, "lib/core");
    test_make_dir_in(work_dir, "lib/core/net");
    test_write_file_in(work_dir, "build.frey",
               "IMPORT std::build FROM std AS build\n"
               "PUBLIC FUNCTION targets(b: build::Builder) RETURNS build::Graph:\n"
               "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
               "\tb.public_module(\"core::net\", files: ARRAY \"lib/core/net.frey\" END)\n"
               "\tb.public_module(\"core::net::http\", files: ARRAY \"lib/core/net/http.frey\" END)\n"
               "\tVARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
               "\tRETURN b.graph(ARRAY app END)\n"
               "END FUNCTION targets\n");
    test_write_file_in(work_dir, "lib/core.frey",
               "PUBLIC CONSTANT ANSWER: integer = 42\n"
               "PUBLIC FUNCTION answer() RETURNS integer:\n"
               "\tRETURN ANSWER\n"
               "END FUNCTION answer\n");
    test_write_file_in(work_dir, "lib/core/net.frey",
               "PUBLIC CONSTANT NET: integer = 7\n");
    test_write_file_in(work_dir, "lib/core/net/http.frey",
               "PUBLIC FUNCTION status() RETURNS integer:\n"
               "\tRETURN 200\n"
               "END FUNCTION status\n");

    /* Full path: access is core::net::http::status, and no
       short name is bound. */
    expect_ok("IMPORT core::net::http FROM core\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(core::net::http::status())\n"
    	"END FUNCTION main\n");
    expect_load_error("IMPORT core::net::http FROM core\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(http::status())\n"
    	"END FUNCTION main\n",
                 NULL);
    /* The crate prefix may be omitted where from repeats it. */
    expect_ok("IMPORT net::http FROM core\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(core::net::http::status())\n"
    	"END FUNCTION main\n");

    /* Alias: access is http::status. */
    expect_ok("IMPORT core::net::http FROM core AS http\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(http::status())\n"
    	"END FUNCTION main\n");

    /* Uses: one declaration bound directly, from a submodule
       and from a crate root; the module stays unbound. */
    expect_ok("USES status FROM core::net::http\n"
    	"USES ANSWER FROM core\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(status() + ANSWER)\n"
    	"END FUNCTION main\n");
    expect_load_error("USES status FROM core::net::http\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(http::status())\n"
    	"END FUNCTION main\n",
                 NULL);

    /* Plain errors, named by crate-qualified path. */
    expect_load_error("IMPORT \"core/net/http\" AS http\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(http::status())\n"
    	"END FUNCTION main\n",
                 "a string is not an import path");
    expect_load_error("IMPORT nope FROM nope\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n",
                 "unknown crate 'nope'");
    expect_load_error("IMPORT core::nope FROM core\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n",
                 "module 'core::nope' is not in the declared "
                 "module tree");
    expect_load_error("USES nope FROM core::net::http\n"
    	"PRIVATE FUNCTION main() RETURNS void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n",
                 "module 'core::net::http' has no declaration "
                 "'nope'");
}
