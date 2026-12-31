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
#include "freya/compiler.h"
#include "freya/core.h"
#include "freya/loader.h"
#include "freya/vm.h"
#include "../test_util.h"

/* Regression: imports have one form, FROM parent IMPORT
   item, item AS alias. An item names a declaration of the
   parent module or a submodule of it; a crate root binds
   whole by naming itself. A visibility before FROM
   re-exports a declaration item; a whole-module binding is
   always local. There is no star item and nothing is
   imported or re-exported implicitly. A bound name that
   collides with a declaration or another bound name is
   renamed with AS; an alias that itself collides is an
   error. The old IMPORT ... FROM ..., USES ... FROM ...,
   and USE alias::name forms, including the spread
   USE alias::*, are plain parse errors with no migration
   hint. On the previous surface the accepted programs
   below did not parse and the rejected ones ran. */

static char import_work_dir[256];

typedef struct {
    int status;
    char output[4096];
    char diagnostics[4096];
} ImportRunResult;

static ImportRunResult run_import_main(const char *source) {
    ImportRunResult result;
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaProgram program;
    char path[512];
    FILE *capture;
    long size;
    memset(&result, 0, sizeof result);
    test_write_file_in(import_work_dir, "src/main.frey", source);
    snprintf(path, sizeof path, "%s/src/main.frey",
             import_work_dir);
    freya_diag_init(&diags);
    result.status =
        freya_load_program(arena, path, &program, &diags);
    if (result.status == 0) {
        freya_check(arena, &program, &diags);
        result.status = freya_diag_has_errors(&diags) ? 1 : 0;
    }
    if (result.status == 0) {
        FreyaCompiledProgram *compiled =
            freya_compile(arena, &program, &diags);
        if (compiled == NULL) {
            result.status = 1;
        } else {
            FreyaVmOptions options;
            memset(&options, 0, sizeof options);
            options.capabilities = FREYA_CAP_ALL;
            capture = tmpfile();
            result.status = freya_vm_run_with_options(
                arena, compiled, &diags, capture, options, NULL);
            fflush(capture);
            size = ftell(capture);
            rewind(capture);
            if (size > 0) {
                size_t want =
                    (size_t)size < sizeof result.output - 1
                        ? (size_t)size
                        : sizeof result.output - 1;
                size_t got =
                    fread(result.output, 1, want, capture);
                result.output[got] = '\0';
            }
            fclose(capture);
            freya_compiled_program_free(compiled);
        }
    }
    if (freya_diag_has_errors(&diags)) {
        size_t i;
        size_t used = 0;
        for (i = 0; i < diags.items.count; i++) {
            const FreyaDiag *diag =
                (const FreyaDiag *)freya_vec_get(&diags.items, i);
            used += (size_t)snprintf(
                result.diagnostics + used,
                sizeof result.diagnostics - used, "%s\n",
                diag->message);
        }
        result.status = 1;
    }
    freya_arena_free(arena);
    return result;
}

static void expect_import_output(const char *source,
                                 const char *expected) {
    ImportRunResult result = run_import_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static void expect_import_error(const char *source,
                                const char *needle) {
    ImportRunResult result = run_import_main(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

static void expect_plain_error(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["),
        result.diagnostics);
    /* Plain errors: no migration hint, no removed-spelling
       diagnostic naming the new form as a rewrite. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write 'FROM"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
}

void test_regression_199_from_import_syntax(void) {
    long pid;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(import_work_dir, sizeof import_work_dir,
             "freya-regression-199-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_EQUAL_INT(0, _mkdir(import_work_dir));
#else
    TEST_ASSERT_EQUAL_INT(0, mkdir(import_work_dir, 0700));
#endif
    test_make_dir_in(import_work_dir, "src");
    test_make_dir_in(import_work_dir, "lib");
    test_write_file_in(
        import_work_dir, "build.frey",
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE build::Graph:\n"
        "\tb.crate(\"lib\", root: \"lib/lib.frey\")\n"
        "\tb.crate(\"mid\", root: \"lib/mid.frey\")\n"
        "\tb.crate(\"left\", root: \"lib/left.frey\")\n"
        "\tb.public_module(\"lib::inner\", files: ARRAY \"lib/inner.frey\", \"lib/inner2.frey\" END)\n"
        "\tb.module(\"lib::hidden\", files: ARRAY \"lib/hidden.frey\" END)\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(
        import_work_dir, "lib/lib.frey",
        "PUBLIC IMMUTABLE VALUE CONSTANT ANSWER: integer = 42\n"
        "PUBLIC FUNCTION add(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION secret() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION secret\n"
        "EXPORT FUNCTION exported() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 7\n"
        "END FUNCTION exported\n");
    test_write_file_in(
        import_work_dir, "lib/mid.frey",
        "PUBLIC FROM lib IMPORT add, ANSWER\n"
        "EXPORT FROM lib IMPORT exported\n"
        "FROM lib IMPORT add AS hidden_add\n"
        "PUBLIC FUNCTION via(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN add(a, b)\n"
        "END FUNCTION via\n");
    /* The same import in two files of one module binds
       once, for a declaration item and a whole module. */
    test_write_file_in(
        import_work_dir, "lib/inner.frey",
        "FROM lib IMPORT add\n"
        "FROM std IMPORT math\n"
        "PUBLIC FUNCTION first() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN add(math::gcd(12, 18), 1)\n"
        "END FUNCTION first\n");
    test_write_file_in(
        import_work_dir, "lib/inner2.frey",
        "FROM lib IMPORT add\n"
        "FROM std IMPORT math\n"
        "PUBLIC FUNCTION second() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN add(math::gcd(8, 12), 2)\n"
        "END FUNCTION second\n");
    test_write_file_in(
        import_work_dir, "lib/hidden.frey",
        "PUBLIC FUNCTION bonus() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION bonus\n");
    /* A crate root whose declaration shares the crate
       name: the whole module binds, and the declaration is
       reached through it. */
    test_write_file_in(
        import_work_dir, "lib/left.frey",
        "PUBLIC FUNCTION left() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 5\n"
        "END FUNCTION left\n");

    /* Single, multiple, aliased, and whole-module items
       over the standard library. */
    expect_output(
        "FROM std::strings IMPORT capitalize\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(capitalize(\"freya\"))\n"
        "END FUNCTION main\n",
        "Freya\n");
    expect_output(
        "FROM std::strings IMPORT capitalize, reverse AS backwards\n"
        "FROM std IMPORT math AS m\n"
        "FROM std::build IMPORT Builder AS BuildBuilder\n"
        "PRIVATE FUNCTION takes(IMMUTABLE VALUE b: BuildBuilder) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION takes\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(capitalize(backwards(\"ayerf\")))\n"
        "\tprint(m::gcd(12, 18))\n"
        "\tprint(\"built\")\n"
        "END FUNCTION main\n",
        "Freya\n6\nbuilt\n");

    /* Collision with an own declaration requires AS. */
    expect_error(
        "FROM std::strings IMPORT capitalize\n"
        "PRIVATE FUNCTION capitalize(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN text\n"
        "END FUNCTION capitalize\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(capitalize(\"x\"))\n"
        "END FUNCTION main\n",
        "collides with a declaration");
    expect_output(
        "FROM std::strings IMPORT capitalize AS cap\n"
        "PRIVATE FUNCTION capitalize(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN text\n"
        "END FUNCTION capitalize\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(cap(\"x\"))\n"
        "\tprint(capitalize(\"y\"))\n"
        "END FUNCTION main\n",
        "X\ny\n");
    /* An alias that itself collides, and one name bound by
       two items, are plain errors. */
    expect_error(
        "FROM std::strings IMPORT capitalize AS reverse, reverse\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(reverse(\"x\"))\n"
        "END FUNCTION main\n",
        "bound twice");
    expect_error(
        "FROM std IMPORT strings\n"
        "FROM std::math IMPORT gcd AS strings\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(strings::capitalize(\"x\"))\n"
        "END FUNCTION main\n",
        "bound twice");
    expect_error(
        "FROM std IMPORT strings AS capitalize\n"
        "PRIVATE FUNCTION capitalize(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN text\n"
        "END FUNCTION capitalize\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(capitalize(\"x\"))\n"
        "END FUNCTION main\n",
        "collides with a declaration");

    /* No star, and the old forms are plain errors. */
    expect_plain_error(
        "FROM std::strings IMPORT *\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "IMPORT std::strings FROM std AS strings\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(strings::capitalize(\"x\"))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "IMPORT std::strings FROM std\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "USES capitalize FROM std::strings\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(capitalize(\"x\"))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "FROM std IMPORT strings\n"
        "PRIVATE USE strings::capitalize\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(capitalize(\"x\"))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "FROM std IMPORT strings\n"
        "PUBLIC USE strings::*\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    /* USE is an ordinary identifier again. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE USE: integer = 42\n"
        "\tprint(USE)\n"
        "END FUNCTION main\n",
        "42\n");

    /* The declared tree: whole crate, submodule, re-export
       chains, and the multi-file module. */
    expect_import_output(
        "FROM lib IMPORT lib\n"
        "FROM mid IMPORT mid\n"
        "FROM mid IMPORT add AS sum, ANSWER, exported\n"
        "FROM lib IMPORT inner\n"
        "FROM left IMPORT left\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(1, 2))\n"
        "\tprint(mid::add(3, 4) + sum(5, 6))\n"
        "\tprint(ANSWER + exported())\n"
        "\tprint(inner::first() + inner::second())\n"
        "\tprint(left::left())\n"
        "END FUNCTION main\n",
        "3\n18\n49\n13\n5\n");
    /* Nothing implicit: a declaration item does not bind
       its module, and a private import does not
       re-export. */
    expect_import_error(
        "FROM lib IMPORT add\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::add(1, 2))\n"
        "END FUNCTION main\n",
        "unknown enumeration 'lib'");
    expect_import_error(
        "FROM mid IMPORT hidden_add\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(hidden_add(1, 2))\n"
        "END FUNCTION main\n",
        "has no declaration 'hidden_add'");
    /* Visibility: private declarations and private
       modules stay private, and a whole module is never
       re-exported. */
    expect_import_error(
        "FROM lib IMPORT secret\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(secret())\n"
        "END FUNCTION main\n",
        "private in module 'lib'");
    expect_import_error(
        "FROM lib IMPORT hidden\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(hidden::bonus())\n"
        "END FUNCTION main\n",
        "module 'lib::hidden' is private");
    expect_import_error(
        "PUBLIC FROM lib IMPORT lib\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::ANSWER)\n"
        "END FUNCTION main\n",
        "cannot be re-exported");
    /* Re-exporting a private declaration, and promoting a
       PUBLIC declaration to EXPORT, are errors. */
    test_write_file_in(
        import_work_dir, "lib/mid.frey",
        "PUBLIC FROM lib IMPORT secret\n");
    expect_import_error(
        "FROM mid IMPORT mid\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "private in module 'lib'");
    test_write_file_in(
        import_work_dir, "lib/mid.frey",
        "EXPORT FROM lib IMPORT add\n");
    expect_import_error(
        "FROM mid IMPORT mid\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "EXPORT import re-exports only EXPORT");
}
