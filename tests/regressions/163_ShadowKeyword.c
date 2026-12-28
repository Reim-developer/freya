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
   its resolved USE and USES bindings of functions and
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
        "IMPORT std::build FROM std AS build\n"
        "PUBLIC FUNCTION targets(b: build::Builder) RETURNS "
        "build::Graph:\n"
        "\tb.crate(\"lib\", root: \"lib/lib.frey\")\n"
        "\tVARIABLE app: build::Target = "
        "b.freya_test(\"app\", entry: \"src/main.frey\")\n"
        "\tRETURN b.graph(ARRAY app END)\n"
        "END FUNCTION targets\n");
    test_write_file_in(work_dir, "lib/lib.frey", lib_source);
    test_write_file_in(
        work_dir, "src/main.frey",
        "IMPORT lib FROM lib\n"
        "PRIVATE CONSTANT guard_value: integer = 7\n"
        "PRIVATE FUNCTION hidden() RETURNS integer:\n"
        "\tRETURN guard_value\n"
        "END FUNCTION hidden\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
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
        "\tPUBLIC FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION pair() RETURNS (integer, integer):\n"
        "\tRETURN (3, 4)\n"
        "END FUNCTION pair\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE count: integer = 1\n"
        "\tIF count GREATER THAN 0:\n"
        "\t\tSHADOW VARIABLE count: integer = count + 1\n"
        "\t\tprint(count)\n"
        "\tEND\n"
        "\tprint(count)\n"
        "\tMUTABLE VARIABLE total: integer = 10\n"
        "\tIF total GREATER THAN 0:\n"
        "\t\tMUTABLE SHADOW VARIABLE total: integer = total + 5\n"
        "\t\tBIND total + 1 TO total\n"
        "\t\tprint(total)\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tVARIABLE item: integer = 99\n"
        "\tFOR SHADOW item: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(item)\n"
        "\tEND\n"
        "\tprint(item)\n"
        "\tVARIABLE value: integer = 7\n"
        "\tVARIABLE outcome: Result OF integer AND string = Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(SHADOW value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(value)\n"
        "\tVARIABLE q: integer = 0\n"
        "\tIF q EQUAL 0:\n"
        "\t\tVARIABLE (SHADOW q: integer, r: integer) = pair()\n"
        "\t\tprint(q + r)\n"
        "\tEND\n"
        "\tMUTABLE VARIABLE counter: Counter = NEW Counter(n: 5)\n"
        "\tIF counter.n GREATER THAN 0:\n"
        "\t\tSHADOW REFERENCE VARIABLE counter: Counter = counter\n"
        "\t\tBIND 6 TO counter.n\n"
        "\t\tprint(counter.n)\n"
        "\tEND\n"
        "\tprint(counter.n)\n"
        "\tVARIABLE width: integer = 2\n"
        "\tVARIABLE render: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (SHADOW width: integer) RETURNS integer:\n"
        "\t\tRETURN width * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tprint(width)\n"
        "END FUNCTION main\n",
        "2\n1\n16\n10\n1\n2\n99\n8\n7\n7\n6\n6\n30\n2\n");

    /* Macro-generated bindings are exempt: the writer did
       not type them. */
    expect_output(
        "PRIVATE TEMPLATE bump():\n"
        "\tVARIABLE total: integer = 100\n"
        "\tprint(total)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 1\n"
        "\tIF total GREATER THAN 0:\n"
        "\t\tbump!()\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "100\n1\n");

    {
        /* Shadowing without shadow names the binding and the
           original declaration position. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE count: integer = 1\n"
            "\tIF count GREATER THAN 0:\n"
            "\t\tVARIABLE count: integer = 2\n"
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
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tSHADOW VARIABLE count: integer = 1\n"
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
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE count: integer = 1\n"
            "\tSHADOW VARIABLE count: integer = 2\n"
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
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE item: integer = 1\n"
            "\tFOR item: integer IN ARRAY 1 END:\n"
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
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE value: integer = 1\n"
            "\tVARIABLE outcome: Result OF integer AND string = Success(2)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(value):\n"
            "\t\t\tprint(value)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(message):\n"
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
    "PRIVATE CONSTANT limit: integer = 10\n"                       \
    "PRIVATE FUNCTION helper() RETURNS integer:\n"                  \
    "\tRETURN 1\n"                                                 \
    "END FUNCTION helper\n"                                        \
    "PRIVATE FUNCTION pair() RETURNS (integer, integer):\n"         \
    "\tRETURN (3, 4)\n"                                            \
    "END FUNCTION pair\n"                                          \
    "PRIVATE STRUCTURE Res:\n"                                     \
    "\tPUBLIC FIELD name: string\n"                                \
    "END STRUCTURE Res\n"                                          \
    "IMPLEMENT Res:\n"                                             \
    "\tPUBLIC FUNCTION close(MUTABLE VARIABLE SELF: Res) "          \
    "RETURNS void:\n"                                              \
    "\t\tprint(\"close\")\n"                                        \
    "\tEND FUNCTION close\n"                                       \
    "END IMPLEMENT Res\n"
    {
        static const char *const bare_constant[] = {
            /* local */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE limit: integer = 2\n"
            "\tprint(limit)\n"
            "END FUNCTION main\n",
            /* parameter */
            MODULE_PRELUDE
            "PRIVATE FUNCTION probe(limit: integer) RETURNS "
            "integer:\n"
            "\tRETURN limit\n"
            "END FUNCTION probe\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(probe(1))\n"
            "END FUNCTION main\n",
            /* anonymous function parameter */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE render: Function(integer) RETURNS "
            "integer = ANONYMOUS FUNCTION (limit: integer) "
            "RETURNS integer:\n"
            "\t\tRETURN limit\n"
            "\tEND\n"
            "\tprint(render(3))\n"
            "END FUNCTION main\n",
            /* loop variable */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tFOR limit: integer IN ARRAY 1 END:\n"
            "\t\tprint(limit)\n"
            "\tEND\n"
            "END FUNCTION main\n",
            /* pattern binding */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE outcome: Result OF integer AND string "
            "= Success(8)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(limit):\n"
            "\t\t\tprint(limit)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            /* destructuring binding */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE (limit: integer, r: integer) = pair()\n"
            "\tprint(limit + r)\n"
            "END FUNCTION main\n",
            /* select binding */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE ch: Channel OF integer = NEW Channel "
            "OF integer(capacity: 1)\n"
            "\tch.send(9)\n"
            "\tSELECT:\n"
            "\t\tCASE limit = ch.recv():\n"
            "\t\t\tprint(limit.value_or(-1))\n"
            "\t\tEND\n"
            "\t\tDEFAULT:\n"
            "\t\t\tprint(-2)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            /* USING resource */
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tUSING limit: Res = NEW Res(name: \"a\"):\n"
            "\t\tprint(limit.name)\n"
            "\tEND\n"
            "END FUNCTION main\n",
        };
        static const char *const bare_function[] = {
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE helper: integer = 2\n"
            "\tprint(helper)\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION probe(helper: integer) RETURNS "
            "integer:\n"
            "\tRETURN helper\n"
            "END FUNCTION probe\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(probe(1))\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE render: Function(integer) RETURNS "
            "integer = ANONYMOUS FUNCTION (helper: integer) "
            "RETURNS integer:\n"
            "\t\tRETURN helper\n"
            "\tEND\n"
            "\tprint(render(3))\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tFOR helper: integer IN ARRAY 1 END:\n"
            "\t\tprint(helper)\n"
            "\tEND\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE outcome: Result OF integer AND string "
            "= Success(8)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(helper):\n"
            "\t\t\tprint(helper)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE (helper: integer, r: integer) = "
            "pair()\n"
            "\tprint(helper + r)\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE ch: Channel OF integer = NEW Channel "
            "OF integer(capacity: 1)\n"
            "\tch.send(9)\n"
            "\tSELECT:\n"
            "\t\tCASE helper = ch.recv():\n"
            "\t\t\tprint(helper.value_or(-1))\n"
            "\t\tEND\n"
            "\t\tDEFAULT:\n"
            "\t\t\tprint(-2)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n",
            MODULE_PRELUDE
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tUSING helper: Res = NEW Res(name: \"a\"):\n"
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
        "PRIVATE FUNCTION probe(SHADOW limit: integer) "
        "RETURNS integer:\n"
        "\tRETURN limit\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(probe(1))\n"
        "\tIF TRUE:\n"
        "\t\tSHADOW VARIABLE limit: integer = limit + 1\n"
        "\t\tprint(limit)\n"
        "\tEND\n"
        "\tVARIABLE render: Function(integer) RETURNS "
        "integer = ANONYMOUS FUNCTION (SHADOW limit: "
        "integer) RETURNS integer:\n"
        "\t\tRETURN limit * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tFOR SHADOW limit: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(limit)\n"
        "\tEND\n"
        "\tVARIABLE outcome: Result OF integer AND string = "
        "Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(SHADOW limit):\n"
        "\t\t\tprint(limit)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tVARIABLE (SHADOW limit: integer, r: integer) = "
        "pair()\n"
        "\t\tprint(limit + r)\n"
        "\tEND\n"
        "\tVARIABLE ch: Channel OF integer = NEW Channel OF "
        "integer(capacity: 1)\n"
        "\tch.send(9)\n"
        "\tSELECT:\n"
        "\t\tCASE SHADOW limit = ch.recv():\n"
        "\t\t\tprint(limit.value_or(-1))\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(-2)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tUSING SHADOW limit: Res = NEW Res(name: \"a\"):\n"
        "\t\tprint(limit.name)\n"
        "\tEND\n"
        "\tprint(limit)\n"
        "END FUNCTION main\n",
        "1\n11\n30\n1\n2\n8\n7\n9\na\nclose\n10\n");
    expect_output(
        MODULE_PRELUDE
        "PRIVATE FUNCTION probe(SHADOW helper: integer) "
        "RETURNS integer:\n"
        "\tRETURN helper\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(probe(1))\n"
        "\tIF TRUE:\n"
        "\t\tSHADOW VARIABLE helper: integer = helper() + 1\n"
        "\t\tprint(helper)\n"
        "\tEND\n"
        "\tVARIABLE render: Function(integer) RETURNS "
        "integer = ANONYMOUS FUNCTION (SHADOW helper: "
        "integer) RETURNS integer:\n"
        "\t\tRETURN helper * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tFOR SHADOW helper: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(helper)\n"
        "\tEND\n"
        "\tVARIABLE outcome: Result OF integer AND string = "
        "Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(SHADOW helper):\n"
        "\t\t\tprint(helper)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tVARIABLE (SHADOW helper: integer, r: integer) "
        "= pair()\n"
        "\t\tprint(helper + r)\n"
        "\tEND\n"
        "\tVARIABLE ch: Channel OF integer = NEW Channel OF "
        "integer(capacity: 1)\n"
        "\tch.send(9)\n"
        "\tSELECT:\n"
        "\t\tCASE SHADOW helper = ch.recv():\n"
        "\t\t\tprint(helper.value_or(-1))\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(-2)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tUSING SHADOW helper: Res = NEW Res(name: \"a\"):\n"
        "\t\tprint(helper.name)\n"
        "\tEND\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "1\n2\n30\n1\n2\n8\n7\n9\na\nclose\n1\n");
#undef MODULE_PRELUDE

    /* An overload set name is a module-level function name. */
    expect_shadow_error(
        "PRIVATE OVERLOAD FUNCTION render(value: integer) "
        "RETURNS string:\n"
        "\tRETURN \"int\"\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION render(value: string) "
        "RETURNS string:\n"
        "\tRETURN \"str\"\n"
        "END FUNCTION render\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE render: integer = 1\n"
        "\tprint(render)\n"
        "END FUNCTION main\n",
        "'render' shadows the module-level function");
    expect_output(
        "PRIVATE OVERLOAD FUNCTION render(value: integer) "
        "RETURNS string:\n"
        "\tRETURN \"int\"\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION render(value: string) "
        "RETURNS string:\n"
        "\tRETURN \"str\"\n"
        "END FUNCTION render\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tIF TRUE:\n"
        "\t\tSHADOW VARIABLE render: integer = 1\n"
        "\t\tprint(render)\n"
        "\tEND\n"
        "\tprint(render(1))\n"
        "END FUNCTION main\n",
        "1\nint\n");

    /* Resolved USE, USES, and spread bindings of a function
       are module-level names; a USE binding of a type is
       not. */
    expect_shadow_error(
        "IMPORT std::math FROM std AS math\n"
        "PRIVATE USE math::gcd AS divisor\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE divisor: integer = 1\n"
        "\tprint(divisor)\n"
        "END FUNCTION main\n",
        "'divisor' shadows the module-level USE binding");
    expect_shadow_error(
        "USES lcm FROM std::math\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE lcm: integer = 1\n"
        "\tprint(lcm)\n"
        "END FUNCTION main\n",
        "'lcm' shadows the module-level USE binding");
    expect_shadow_error(
        "IMPORT std::math FROM std AS math\n"
        "PRIVATE USE math::*\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE gcd: integer = 1\n"
        "\tprint(gcd)\n"
        "END FUNCTION main\n",
        "'gcd' shadows the module-level USE binding");
    expect_output(
        "IMPORT std::math FROM std AS math\n"
        "PRIVATE USE math::gcd AS divisor\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tIF TRUE:\n"
        "\t\tSHADOW VARIABLE divisor: integer = 1\n"
        "\t\tprint(divisor)\n"
        "\tEND\n"
        "\tprint(divisor(6, 4))\n"
        "END FUNCTION main\n",
        "1\n2\n");
    expect_output(
        "USES Builder FROM std::build\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE Builder: integer = 4\n"
        "\tprint(Builder)\n"
        "END FUNCTION main\n",
        "4\n");

    /* Builtin functions and type names are not shadowed by
       a scoped binding. */
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION clamp(min: integer, max: integer) "
        "RETURNS integer:\n"
        "\tRETURN min + max\n"
        "END FUNCTION clamp\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE Point: integer = 3\n"
        "\tprint(clamp(1, 2) + Point)\n"
        "\tprint(min(4, 5))\n"
        "END FUNCTION main\n",
        "6\n4\n");

    /* Macro-generated bindings stay exempt against a
       module-level name too. */
    expect_output(
        "PRIVATE CONSTANT limit: integer = 10\n"
        "PRIVATE TEMPLATE bump():\n"
        "\tVARIABLE limit: integer = 100\n"
        "\tprint(limit)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tbump!()\n"
        "\tprint(limit)\n"
        "END FUNCTION main\n",
        "100\n10\n");

    /* An imported module: a binding shadowing its own
       constant is an error bare and accepted with SHADOW,
       and a lib local reusing the entry module's private
       function and constant names shadows nothing. */
    {
        char diagnostics[4096];
        int status = check_imported_module(
            "PRIVATE CONSTANT limit: integer = 10\n"
            "PUBLIC FUNCTION probe() RETURNS integer:\n"
            "\tVARIABLE limit: integer = 2\n"
            "\tRETURN limit\n"
            "END FUNCTION probe\n"
            "PUBLIC FUNCTION guard() RETURNS integer:\n"
            "\tVARIABLE hidden: integer = 5\n"
            "\tVARIABLE guard_value: integer = 3\n"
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
            "PRIVATE CONSTANT limit: integer = 10\n"
            "PUBLIC FUNCTION probe() RETURNS integer:\n"
            "\tSHADOW VARIABLE limit: integer = limit + 1\n"
            "\tRETURN limit\n"
            "END FUNCTION probe\n"
            "PUBLIC FUNCTION guard() RETURNS integer:\n"
            "\tVARIABLE hidden: integer = 5\n"
            "\tVARIABLE guard_value: integer = 3\n"
            "\tRETURN hidden + guard_value\n"
            "END FUNCTION guard\n",
            diagnostics, sizeof diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, status, diagnostics);
    }
}
