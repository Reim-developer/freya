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

/* Regression: visibility is three tiers, one per
   declaration. PRIVATE is the module, PUBLIC is the
   project (the defining package), EXPORT is outside the
   package, the stable API. EXPORT includes PUBLIC
   includes PRIVATE for access: an exported item is usable
   in its module, in the project, and outside the package.
   Stacked tiers (EXPORT PUBLIC, EXPORT PRIVATE, PUBLIC
   EXPORT) are compile errors. An EXPORT import re-exports only
   EXPORT declarations; a PUBLIC import re-exports within the
   project. Cross-package access to a PUBLIC declaration
   is rejected; the std surface is EXPORT. */

static char tier_work_dir[256];

typedef struct {
    int status;
    char diagnostics[4096];
} TierLoadResult;

static TierLoadResult load_tier_main(const char *source) {
    TierLoadResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    size_t i;
    size_t used = 0;
    memset(&result, 0, sizeof result);
    test_write_file_in(tier_work_dir, "src/main.frey", source);
    snprintf(path, sizeof path, "%s/src/main.frey", tier_work_dir);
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

static void expect_tier_ok(const char *source) {
    TierLoadResult result = load_tier_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
}

static void expect_tier_error(const char *source, const char *needle) {
    TierLoadResult result = load_tier_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

void test_regression_171_export_visibility_tier(void) {
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(tier_work_dir, sizeof tier_work_dir,
             "freya-regression-171-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(tier_work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(tier_work_dir, 0700));
#endif
    test_make_dir_in(tier_work_dir, "src");
    test_make_dir_in(tier_work_dir, "lib");
    test_write_file_in(
        tier_work_dir, "build.frey",
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tb.crate(\"core\", root: \"lib/core.frey\")\n"
        "\tb.export_module(\"core::api\", files: ARRAY \"lib/api.frey\" END)\n"
        "\tb.public_module(\"core::inner\", files: ARRAY \"lib/inner.frey\" END)\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(
        tier_work_dir, "lib/core.frey",
        "FROM core IMPORT api\n"
        "EXPORT FROM core::api IMPORT exported\n"
        "PUBLIC FROM core::api IMPORT project\n"
        "EXPORT IMMUTABLE VALUE CONSTANT ANSWER: integer = 42\n");
    test_write_file_in(
        tier_work_dir, "lib/api.frey",
        "PRIVATE FUNCTION hidden() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION hidden\n"
        "PUBLIC FUNCTION project() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN hidden() + 1\n"
        "END FUNCTION project\n"
        "EXPORT FUNCTION exported() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN project() + 1\n"
        "END FUNCTION exported\n"
        "EXPORT STRUCTURE Point:\n"
        "\tEXPORT MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n");
    test_write_file_in(
        tier_work_dir, "lib/inner.frey",
        "PUBLIC FUNCTION inner() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 7\n"
        "END FUNCTION inner\n");

    /* Hierarchy inside the project: PRIVATE stays in its
       module, PUBLIC and EXPORT are usable from another
       module of the project, and re-exports carry their
       tier. */
    expect_tier_ok("FROM core IMPORT core\n"
              "FROM core IMPORT api\n"
              "FROM core IMPORT inner\n"
              "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
              "\tprint(api::project() + api::exported() + "
              "core::exported() + core::project() + "
              "inner::inner() + core::ANSWER)\n"
              "END FUNCTION main\n");
    expect_tier_error("FROM core IMPORT api\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tprint(api::hidden())\n"
                 "END FUNCTION main\n",
                 "is private in module");

    /* The std surface is EXPORT: usable outside its
       package. */
    expect_tier_ok("FROM std IMPORT math\n"
              "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
              "\tprint(math::gcd(12, 18))\n"
              "END FUNCTION main\n");

    /* Stacked tiers are compile errors, every order. */
    expect_tier_error("EXPORT PUBLIC FUNCTION f() RETURNS IMMUTABLE VALUE void:\n"
                 "\tDO NOTHING\n"
                 "END FUNCTION f\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tDO NOTHING\n"
                 "END FUNCTION main\n",
                 "visibility is declared more than once");
    expect_tier_error("EXPORT PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE void:\n"
                 "\tDO NOTHING\n"
                 "END FUNCTION f\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tDO NOTHING\n"
                 "END FUNCTION main\n",
                 "visibility is declared more than once");
    expect_tier_error("PUBLIC EXPORT FUNCTION f() RETURNS IMMUTABLE VALUE void:\n"
                 "\tDO NOTHING\n"
                 "END FUNCTION f\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tDO NOTHING\n"
                 "END FUNCTION main\n",
                 "visibility is declared more than once");

    /* An EXPORT import re-exports only EXPORT
       declarations: the root re-exporting the PUBLIC
       project function with EXPORT is rejected. */
    test_write_file_in(
        tier_work_dir, "lib/core.frey",
        "FROM core IMPORT api\n"
        "EXPORT FROM core::api IMPORT project\n");
    expect_tier_error("FROM core IMPORT core\n"
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tprint(core::project())\n"
                 "END FUNCTION main\n",
                 "EXPORT import re-exports only EXPORT");
}
