#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif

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
#include "../test_util.h"

/* Regression: shadowing a visible outer binding must be
   declared with the SHADOW keyword, in modifier order
   MUTABLE, SHADOW, REFERENCE, VARIABLE. Every binding form
   is accepted with SHADOW, both error directions are
   rejected, same-scope redeclaration stays a duplicate,
   the initializer reads the outer binding, and scope exit
   restores it. The visible outer names include the
   module-level value names: the module's own constants and
   functions (an overload set under its shared name) and
   its resolved import bindings of functions and
   constants, in the entry module and in an imported
   module alike, while another module's private names,
   builtin functions, and type names are not shadowed.
   On the previous surface the accepted program did not
   parse, and a binding shadowing a module-level name was
   accepted bare while SHADOW on it was rejected. */

static void expect_shadow_error(const char *source,
                                const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "E0306"),
        result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

/* Loads and checks src/main.frey in a staged two-module
   project and returns 0 when it checks clean. The lib
   module declares its own constant; the entry module
   declares a private function and constant whose names a
   lib local may reuse without shadowing anything. */
static int check_imported_module(const char *lib_source,
                                 char *diagnostics,
                                 size_t diagnostics_size) {
    char work_dir[256];
    char path[512];
    long pid;
    FreyaArena *arena;
    FreyaDiagList diags;
    FreyaProgram program;
    int status;
    size_t i;
    size_t used = 0;
#if defined(_WIN32)
    pid = (long)GetCurrentProcessId();
#else
    pid = (long)getpid();
#endif
    snprintf(work_dir, sizeof work_dir,
             "freya-regression-163-%ld-%ld", pid,
             (long)time(NULL));
#if defined(_WIN32)
    TEST_ASSERT_TRUE(_mkdir(work_dir) == 0 || errno == EEXIST);
#else
    TEST_ASSERT_TRUE(mkdir(work_dir, 0700) == 0 ||
                     errno == EEXIST);
#endif
    test_make_dir_in(work_dir, "src");
    test_make_dir_in(work_dir, "lib");
    test_write_file_in(
        work_dir, "build.frey",
        "FROM std IMPORT build\n"
        "PUBLIC FUNCTION targets(IMMUTABLE VALUE b: build::Builder) RETURNS IMMUTABLE VALUE "
        "build::Graph:\n"
        "\tb.crate(\"lib\", root: \"lib/lib.frey\")\n"
        "\tIMMUTABLE VALUE VARIABLE app: build::Target = "
        "b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(work_dir, "lib/lib.frey", lib_source);
    test_write_file_in(
        work_dir, "src/main.frey",
        "FROM lib IMPORT lib\n"
        "PRIVATE IMMUTABLE VALUE CONSTANT guard_value: integer = 7\n"
        "PRIVATE FUNCTION hidden() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN guard_value\n"
        "END FUNCTION hidden\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(lib::probe() + lib::guard() + hidden())\n"
        "END FUNCTION main\n");
    snprintf(path, sizeof path, "%s/src/main.frey", work_dir);
    arena = freya_arena_new();
    freya_diag_init(&diags);
    memset(&program, 0, sizeof program);
    status = freya_load_program(arena, path, &program, &diags);
    if (status == 0) {
        freya_check(arena, &program, &diags);
        status = freya_diag_has_errors(&diags) ? 1 : 0;
    }
    diagnostics[0] = '\0';
    for (i = 0; i < diags.items.count; i++) {
        const FreyaDiag *diag =
            (const FreyaDiag *)freya_vec_get(&diags.items, i);
        used += (size_t)snprintf(diagnostics + used,
                                 diagnostics_size - used,
                                 "%s %s\n", diag->code_name,
                                 diag->message);
    }
    freya_arena_free(arena);
    return status;
}

void test_regression_163_shadow_keyword(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION pair() RETURNS IMMUTABLE VALUE (integer, integer):\n"
        "\tRETURN (3, 4)\n"
        "END FUNCTION pair\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE count: integer = 1\n"
        "\tIF count GREATER THAN 0:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE count: integer = count + 1\n"
        "\t\tprint(count)\n"
        "\tEND\n"
        "\tprint(count)\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 10\n"
        "\tIF total GREATER THAN 0:\n"
        "\t\tMUTABLE VALUE SHADOW VARIABLE total: integer = total + 5\n"
        "\t\tBIND total + 1 TO total\n"
        "\t\tprint(total)\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tIMMUTABLE VALUE VARIABLE item: integer = 99\n"
        "\tFOR IMMUTABLE VALUE SHADOW item: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(item)\n"
        "\tEND\n"
        "\tprint(item)\n"
        "\tIMMUTABLE VALUE VARIABLE value: integer = 7\n"
        "\tIMMUTABLE VALUE VARIABLE outcome: Result OF integer AND string = Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(IMMUTABLE VALUE SHADOW value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(value)\n"
        "\tIMMUTABLE VALUE VARIABLE q: integer = 0\n"
        "\tIF q EQUAL 0:\n"
        "\t\tVARIABLE (IMMUTABLE VALUE SHADOW q: integer, IMMUTABLE VALUE r: integer) = pair()\n"
        "\t\tprint(q + r)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(n: 5)\n"
        "\tIF counter.n GREATER THAN 0:\n"
        "\t\tIMMUTABLE REFERENCE SHADOW VARIABLE counter: Counter = counter\n"
        "\t\tBIND 6 TO counter.n\n"
        "\t\tprint(counter.n)\n"
        "\tEND\n"
        "\tprint(counter.n)\n"
        "\tIMMUTABLE VALUE VARIABLE width: integer = 2\n"
        "\tIMMUTABLE VALUE VARIABLE render: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE SHADOW width: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN width * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tprint(width)\n"
        "END FUNCTION main\n",
        "2\n1\n16\n10\n1\n2\n99\n8\n7\n7\n6\n6\n30\n2\n");

    {
        /* Shadowing without shadow names the binding and the
           original declaration position. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE count: integer = 1\n"
            "\tIF count GREATER THAN 0:\n"
            "\t\tIMMUTABLE VALUE VARIABLE count: integer = 2\n"
            "\t\tprint(count)\n"
            "\tEND\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics,
                   "'count' shadows the binding declared at "
                   "line 2"),
            result.diagnostics);
    }
    {
        /* Shadow without shadowing anything is an error. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE SHADOW VARIABLE count: integer = 1\n"
            "\tprint(count)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "does not shadow"),
            result.diagnostics);
    }
    {
        /* Same-scope redeclaration is a duplicate even with
           shadow. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE count: integer = 1\n"
            "\tIMMUTABLE VALUE SHADOW VARIABLE count: integer = 2\n"
            "\tprint(count)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "already declared"),
            result.diagnostics);
    }
    {
        /* A loop variable and a pattern binding shadow only
           with the keyword. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE item: integer = 1\n"
            "\tFOR IMMUTABLE VALUE item: integer IN ARRAY 1 END:\n"
            "\t\tprint(item)\n"
            "\tEND\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
    }
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE value: integer = 1\n"
            "\tIMMUTABLE VALUE VARIABLE outcome: Result OF integer AND string = Success(2)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(IMMUTABLE VALUE value):\n"
            "\t\t\tprint(value)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
    }

    /* Module-level names: every binding form shadowing the
       module constant or the module function is an error
       bare and accepted with SHADOW. */
#define MODULE_PRELUDE                                             \
    "PRIVATE IMMUTABLE VALUE CONSTANT limit: integer = 10\n"                       \
    "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"                  \
    "\tRETURN 1\n"                                                 \
    "END FUNCTION helper\n"                                        \
    "PRIVATE FUNCTION pair() RETURNS IMMUTABLE VALUE (integer, integer):\n"         \
    "\tRETURN (3, 4)\n"                                            \
    "END FUNCTION pair\n"                                          \
    "PRIVATE STRUCTURE Res:\n"                                     \
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"                                \
    "END STRUCTURE Res\n"                                          \
    "IMPLEMENT Res:\n"                                             \
    "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) "          \
    "RETURNS IMMUTABLE VALUE void:\n"                                              \
    "\t\tprint(\"close\")\n"                                        \
    "\tEND FUNCTION close\n"                                       \
    "END IMPLEMENT Res\n"
    {
        static const char *const bare_constant[] = {
            /* local */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE limit: integer = 2\n"
            "\tprint(limit)\n"
            "END FUNCTION main\n",
            /* parameter */
            MODULE_PRELUDE
            "PRIVATE FUNCTION probe(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tRETURN limit\n"
            "END FUNCTION probe\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(probe(1))\n"
            "END FUNCTION main\n",
            /* anonymous function parameter */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE render: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
            "integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE limit: integer) "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN limit\n"
            "\tEND\n"
            "\tprint(render(3))\n"
            "END FUNCTION main\n",
            /* loop variable */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tFOR IMMUTABLE VALUE limit: integer IN ARRAY 1 END:\n"
            "\t\tprint(limit)\n"
            "\tEND\n"
            "END FUNCTION main\n",
            /* pattern binding */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE outcome: Result OF integer AND string "
            "= Success(8)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(IMMUTABLE VALUE limit):\n"
            "\t\t\tprint(limit)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            /* destructuring binding */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tVARIABLE (IMMUTABLE VALUE limit: integer, IMMUTABLE VALUE r: integer) = pair()\n"
            "\tprint(limit + r)\n"
            "END FUNCTION main\n",
            /* select binding */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel "
            "OF integer(capacity: 1)\n"
            "\tch.send(9)\n"
            "\tSELECT:\n"
            "\t\tCASE IMMUTABLE VALUE limit = ch.recv():\n"
            "\t\t\tprint(limit.value_or(-1))\n"
            "\t\tEND\n"
            "\t\tDEFAULT:\n"
            "\t\t\tprint(-2)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            /* USING resource */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tUSING MUTABLE VALUE limit: Res = NEW Res(name: \"a\"):\n"
            "\t\tprint(limit.name)\n"
            "\tEND\n"
            "END FUNCTION main\n",
        };
        static const char *const bare_function[] = {
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE helper: integer = 2\n"
            "\tprint(helper)\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION probe(IMMUTABLE VALUE helper: integer) RETURNS IMMUTABLE VALUE "
            "integer:\n"
            "\tRETURN helper\n"
            "END FUNCTION probe\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(probe(1))\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE render: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
            "integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE helper: integer) "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tRETURN helper\n"
            "\tEND\n"
            "\tprint(render(3))\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tFOR IMMUTABLE VALUE helper: integer IN ARRAY 1 END:\n"
            "\t\tprint(helper)\n"
            "\tEND\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE outcome: Result OF integer AND string "
            "= Success(8)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(IMMUTABLE VALUE helper):\n"
            "\t\t\tprint(helper)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tVARIABLE (IMMUTABLE VALUE helper: integer, IMMUTABLE VALUE r: integer) = "
            "pair()\n"
            "\tprint(helper + r)\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel "
            "OF integer(capacity: 1)\n"
            "\tch.send(9)\n"
            "\tSELECT:\n"
            "\t\tCASE IMMUTABLE VALUE helper = ch.recv():\n"
            "\t\t\tprint(helper.value_or(-1))\n"
            "\t\tEND\n"
            "\t\tDEFAULT:\n"
            "\t\t\tprint(-2)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tUSING MUTABLE VALUE helper: Res = NEW Res(name: \"a\"):\n"
            "\t\tprint(helper.name)\n"
            "\tEND\n"
            "END FUNCTION main\n",
        };
        size_t i;
        for (i = 0;
             i < sizeof bare_constant / sizeof bare_constant[0];
             i++) {
            expect_shadow_error(
                bare_constant[i],
                "'limit' shadows the module-level constant");
        }
        for (i = 0;
             i < sizeof bare_function / sizeof bare_function[0];
             i++) {
            expect_shadow_error(
                bare_function[i],
                "'helper' shadows the module-level function");
        }
    }
    /* The same forms with SHADOW, against the constant and
       against the function; the initializer and the scope
       exit see the module-level name again. */
    expect_output(
        MODULE_PRELUDE
        "PRIVATE FUNCTION probe(IMMUTABLE VALUE SHADOW limit: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN limit\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(probe(1))\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE limit: integer = limit + 1\n"
        "\t\tprint(limit)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE render: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
        "integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE SHADOW limit: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN limit * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tFOR IMMUTABLE VALUE SHADOW limit: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(limit)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE outcome: Result OF integer AND string = "
        "Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(IMMUTABLE VALUE SHADOW limit):\n"
        "\t\t\tprint(limit)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tVARIABLE (IMMUTABLE VALUE SHADOW limit: integer, IMMUTABLE VALUE r: integer) = "
        "pair()\n"
        "\t\tprint(limit + r)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF "
        "integer(capacity: 1)\n"
        "\tch.send(9)\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE SHADOW limit = ch.recv():\n"
        "\t\t\tprint(limit.value_or(-1))\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(-2)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tUSING MUTABLE VALUE SHADOW limit: Res = NEW Res(name: \"a\"):\n"
        "\t\tprint(limit.name)\n"
        "\tEND\n"
        "\tprint(limit)\n"
        "END FUNCTION main\n",
        "1\n11\n30\n1\n2\n8\n7\n9\na\nclose\n10\n");
    expect_output(
        MODULE_PRELUDE
        "PRIVATE FUNCTION probe(IMMUTABLE VALUE SHADOW helper: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN helper\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(probe(1))\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE helper: integer = helper() + 1\n"
        "\t\tprint(helper)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE render: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE "
        "integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE SHADOW helper: "
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN helper * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tFOR IMMUTABLE VALUE SHADOW helper: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(helper)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE outcome: Result OF integer AND string = "
        "Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(IMMUTABLE VALUE SHADOW helper):\n"
        "\t\t\tprint(helper)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tVARIABLE (IMMUTABLE VALUE SHADOW helper: integer, IMMUTABLE VALUE r: integer) "
        "= pair()\n"
        "\t\tprint(helper + r)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF "
        "integer(capacity: 1)\n"
        "\tch.send(9)\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE SHADOW helper = ch.recv():\n"
        "\t\t\tprint(helper.value_or(-1))\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(-2)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tUSING MUTABLE VALUE SHADOW helper: Res = NEW Res(name: \"a\"):\n"
        "\t\tprint(helper.name)\n"
        "\tEND\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "1\n2\n30\n1\n2\n8\n7\n9\na\nclose\n1\n");
#undef MODULE_PRELUDE

    /* An overload set name is a module-level function name. */
    expect_shadow_error(
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"int\"\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: string) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"str\"\n"
        "END FUNCTION render\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE render: integer = 1\n"
        "\tprint(render)\n"
        "END FUNCTION main\n",
        "'render' shadows the module-level function");
    expect_output(
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: integer) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"int\"\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE value: string) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"str\"\n"
        "END FUNCTION render\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE render: integer = 1\n"
        "\t\tprint(render)\n"
        "\tEND\n"
        "\tprint(render(1))\n"
        "END FUNCTION main\n",
        "1\nint\n");

    /* Resolved import bindings of a function are
       module-level names; an import binding of a type is
       not. */
    expect_shadow_error(
        "FROM std IMPORT math\n"
        "PRIVATE FROM std::math IMPORT gcd AS divisor\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE divisor: integer = 1\n"
        "\tprint(divisor)\n"
        "END FUNCTION main\n",
        "'divisor' shadows the module-level import binding");
    expect_shadow_error(
        "FROM std::math IMPORT lcm\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE lcm: integer = 1\n"
        "\tprint(lcm)\n"
        "END FUNCTION main\n",
        "'lcm' shadows the module-level import binding");
    expect_shadow_error(
        "FROM std IMPORT math\n"
        "FROM std::math IMPORT gcd\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE gcd: integer = 1\n"
        "\tprint(gcd)\n"
        "END FUNCTION main\n",
        "'gcd' shadows the module-level import binding");
    expect_output(
        "FROM std IMPORT math\n"
        "PRIVATE FROM std::math IMPORT gcd AS divisor\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE divisor: integer = 1\n"
        "\t\tprint(divisor)\n"
        "\tEND\n"
        "\tprint(divisor(6, 4))\n"
        "END FUNCTION main\n",
        "1\n2\n");
    expect_output(
        "FROM std::build IMPORT Builder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE Builder: integer = 4\n"
        "\tprint(Builder)\n"
        "END FUNCTION main\n",
        "4\n");

    /* Builtin functions and type names are not shadowed by
       a scoped binding. */
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION clamp(IMMUTABLE VALUE min: integer, IMMUTABLE VALUE max: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN min + max\n"
        "END FUNCTION clamp\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE Point: integer = 3\n"
        "\tprint(clamp(1, 2) + Point)\n"
        "\tprint(min(4, 5))\n"
        "END FUNCTION main\n",
        "6\n4\n");

    /* An imported module: a binding shadowing its own
       constant is an error bare and accepted with SHADOW,
       and a lib local reusing the entry module's private
       function and constant names shadows nothing. */
    {
        char diagnostics[4096];
        int status = check_imported_module(
            "PRIVATE IMMUTABLE VALUE CONSTANT limit: integer = 10\n"
            "PUBLIC FUNCTION probe() RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE VARIABLE limit: integer = 2\n"
            "\tRETURN limit\n"
            "END FUNCTION probe\n"
            "PUBLIC FUNCTION guard() RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE VARIABLE hidden: integer = 5\n"
            "\tIMMUTABLE VALUE VARIABLE guard_value: integer = 3\n"
            "\tRETURN hidden + guard_value\n"
            "END FUNCTION guard\n",
            diagnostics, sizeof diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, status, diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(diagnostics, "E0306"), diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(diagnostics,
                   "'limit' shadows the module-level "
                   "constant"),
            diagnostics);
        TEST_ASSERT_NULL_MESSAGE(
            strstr(diagnostics, "'hidden' shadows"),
            diagnostics);
        TEST_ASSERT_NULL_MESSAGE(
            strstr(diagnostics, "'guard_value' shadows"),
            diagnostics);
    }
    {
        char diagnostics[4096];
        int status = check_imported_module(
            "PRIVATE IMMUTABLE VALUE CONSTANT limit: integer = 10\n"
            "PUBLIC FUNCTION probe() RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE SHADOW VARIABLE limit: integer = limit + 1\n"
            "\tRETURN limit\n"
            "END FUNCTION probe\n"
            "PUBLIC FUNCTION guard() RETURNS IMMUTABLE VALUE integer:\n"
            "\tIMMUTABLE VALUE VARIABLE hidden: integer = 5\n"
            "\tIMMUTABLE VALUE VARIABLE guard_value: integer = 3\n"
            "\tRETURN hidden + guard_value\n"
            "END FUNCTION guard\n",
            diagnostics, sizeof diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, diagnostics);
    }
}
