#include "unity.h"
#include "../test_util.h"

/* Regression: return types are written with the returns
   keyword and constants with constant, in declarations,
   anonymous functions, and function types.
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
        "PRIVATE IMMUTABLE VALUE CONSTANT LIMIT: integer = 3\n"
        "PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer,\n"
        "                       IMMUTABLE VALUE returns: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE pub: integer = f(returns)\n"
        "\tIMMUTABLE VALUE VARIABLE let: integer = pub + 1\n"
        "\tIMMUTABLE VALUE VARIABLE fn: integer = let + 1\n"
        "\tIMMUTABLE VALUE VARIABLE constant: integer = fn + LIMIT\n"
        "\tRETURN constant\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(apply(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * 2, 10))\n"
        "END FUNCTION main\n",
        "25\n");

    expect_plain_error(
        "PRIVATE FUNCTION main() -> void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) -> integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE const LIMIT: integer = 3\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(LIMIT)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "pub FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tlet x: integer = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = fn(x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: fn(integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n");
}
