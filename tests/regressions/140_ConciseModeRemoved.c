#include "unity.h"
#include "../test_util.h"

/* Regression: concise mode and the pipeline operator were
   removed. The per-file header, equation definitions,
   juxtaposition application and currying, operator sections,
   composition, comprehensions, backslash lambdas, bare
   prelude names, and annotation omission are plain errors
   with no migration hint. Explicit forms keep working:
   method calls, partial application through an anonymous
   function, and right shift. On the
   previous surface the first program below ran and printed
   42, so this test fails there. */

static void expect_rejected(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, source);
}

void test_regression_140_concise_mode_removed(void) {
    RunResult result = run_source(
        "enable: concise;\n"
        "\n"
        "main = print $ 42\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NULL(strstr(result.diagnostics,
                            "must be the first declaration"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "unknown mode"));
    TEST_ASSERT_NULL(strstr(result.diagnostics,
                            "only available in"));

    /* Pipeline, dollar application, sections, backslash
       lambdas, and comprehensions. */
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(ARRAY 1, 2 END | GREATER THAN print)\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint $ 42\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs.map((+1)).sum())\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = \\x - GREATER THAN x + 1\n"
        "\tprint(f(41))\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY x * x | x LESS THAN - ARRAY 1, 2 END END\n"
        "\tprint(xs.sum())\n"
        "END FUNCTION main\n");

    /* Juxtaposition, currying, equations, and guards. */
    expect_rejected(
        "PRIVATE FUNCTION add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x + y\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(add 1 2)\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION add(IMMUTABLE VALUE x: integer, IMMUTABLE VALUE y: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x + y\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE inc: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = add(1)\n"
        "\tprint(inc(41))\n"
        "END FUNCTION main\n");
    expect_rejected("fib 0 = 0\nfib n = n\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total: integer = 40\n"
        "\tprint(total)\n"
        "END FUNCTION main\n"
        "classify x\n"
        "BIND 1 TO | x LESS THAN 0\n"
        "BIND 2 TO | TRUE\n");

    /* Bare prelude names are not values or functions. */
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(map(1))\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(filter(1))\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(sum(ARRAY 1, 2 END))\n"
        "END FUNCTION main\n");
    expect_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(even(2))\n"
        "END FUNCTION main\n");

    /* Composition is not an operator; >> is right shift
       and ^ is bitwise xor. */
    expect_rejected(
        "PRIVATE FUNCTION inc(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION inc\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = inc >> inc\n"
        "\tprint(f(40))\n"
        "END FUNCTION main\n");

    /* Annotation omission is diagnosed without naming a
       mode. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE total = 42\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "missing type annotation"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "outside"));

    /* Explicit forms keep working. */
    result = run_source(
        "PRIVATE FUNCTION total(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN values.sum()\n"
        "END FUNCTION total\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE base: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE inc: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE base (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + base\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, -2, 3 END\n"
        "\tprint(inc(2))\n"
        "\tprint(xs.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x + 1).filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x GREATER THAN 0).sum())\n"
        "\tprint(8 >> 1)\n"
        "\tprint(5 ^ 3)\n"
        "\tprint(total(1, 2, 3))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n6\n4\n6\n6\n", result.output);
}
