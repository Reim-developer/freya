#include "unity.h"
#include "../test_util.h"

/* Regression: return types are written with the returns
   keyword and constants with constant, in declarations,
   anonymous functions, function types, templates, and macros.
   The arrow, const, pub, let, and fn forms are plain errors
   with no migration hint, and pub, let, fn, returns, and
   constant remain ordinary identifiers outside the positions
   that introduce them. On the previous surface the accepted
   program did not parse and the rejected programs carried
   removed-spelling diagnostics, so this test fails there. */

static void expect_plain_error(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["), result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "E0203"));
}

void test_regression_160_returns_constant_old_keywords(void) {
    expect_output(
        "private constant LIMIT: integer = 3\n"
        "private function apply(f: Function(integer) returns integer,\n"
        "                       returns: integer) returns integer:\n"
        "\tvariable pub: integer = f(returns)\n"
        "\tvariable let: integer = pub + 1\n"
        "\tvariable fn: integer = let + 1\n"
        "\tvariable constant: integer = fn + LIMIT\n"
        "\treturn constant\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(apply(anonymous function (x: integer) returns integer"
        " => x * 2, 10))\n"
        "end\n",
        "25\n");

    /* Template and macro return declarations use returns. */
    expect_output(
        "private template twice(value: integer) returns integer:\n"
        "\treturn value * 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(twice!(21))\n"
        "end\n",
        "42\n");

    expect_plain_error(
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n");
    expect_plain_error(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) -> integer = anonymous "
        "function (x: integer) returns integer => x\n"
        "\tprint(f(1))\n"
        "end\n");
    expect_plain_error(
        "private const LIMIT: integer = 3\n"
        "private function main() returns void:\n"
        "\tprint(LIMIT)\n"
        "end\n");
    expect_plain_error(
        "pub function main() returns void:\n"
        "\tprint(1)\n"
        "end\n");
    expect_plain_error(
        "private function main() returns void:\n"
        "\tlet x: integer = 1\n"
        "\tprint(x)\n"
        "end\n");
    expect_plain_error(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = "
        "fn(x: integer) returns integer => x\n"
        "\tprint(f(1))\n"
        "end\n");
    expect_plain_error(
        "private function main() returns void:\n"
        "\tvariable f: fn(integer) returns integer = anonymous "
        "function (x: integer) returns integer => x\n"
        "\tprint(f(1))\n"
        "end\n");
}
