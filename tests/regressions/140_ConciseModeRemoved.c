#include "unity.h"
#include "../test_util.h"

/* Regression: concise mode and the pipeline operator were
   removed. The per-file header, equation definitions,
   juxtaposition application and currying, operator sections,
   composition, comprehensions, backslash lambdas, bare
   prelude names, and annotation omission are plain errors
   with no migration hint. Explicit forms keep working:
   method calls, partial application through an anonymous
   function, right shift, and macro dollar forms. On the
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
        "private function main() returns void:\n"
        "\tprint([1, 2] |> print)\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tprint $ 42\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tvariable xs: integer[] = [1, 2]\n"
        "\tprint(xs.map((+1)).sum())\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = \\x -> x + 1\n"
        "\tprint(f(41))\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tvariable xs: integer[] = [x * x | x <- [1, 2]]\n"
        "\tprint(xs.sum())\n"
        "end\n");

    /* Juxtaposition, currying, equations, and guards. */
    expect_rejected(
        "private function add(x: integer, y: integer) returns integer:\n"
        "\treturn x + y\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(add 1 2)\n"
        "end\n");
    expect_rejected(
        "private function add(x: integer, y: integer) returns integer:\n"
        "\treturn x + y\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable inc: Function(integer) returns integer = add(1)\n"
        "\tprint(inc(41))\n"
        "end\n");
    expect_rejected("fib 0 = 0\nfib n = n\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tvariable total: integer = 40\n"
        "\tprint(total)\n"
        "end\n"
        "classify x\n"
        "| x < 0 = 1\n"
        "| true = 2\n");

    /* Bare prelude names are not values or functions. */
    expect_rejected(
        "private function main() returns void:\n"
        "\tprint(map(1))\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tprint(filter(1))\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tprint(sum([1, 2]))\n"
        "end\n");
    expect_rejected(
        "private function main() returns void:\n"
        "\tprint(even(2))\n"
        "end\n");

    /* Composition is not an operator; >> is right shift
       and ^ is bitwise xor. */
    expect_rejected(
        "private function inc(x: integer) returns integer:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable f: Function(integer) returns integer = inc >> inc\n"
        "\tprint(f(40))\n"
        "end\n");

    /* Annotation omission is diagnosed without naming a
       mode. */
    result = run_source(
        "private function main() returns void:\n"
        "\tvariable total = 42\n"
        "\tprint(total)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "missing type annotation"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "outside"));

    /* Explicit forms keep working. */
    result = run_source(
        "private macro_rules! total:\n"
        "\t() => { 0 }\n"
        "\t($first:expr $(, $rest:expr)*) => "
        "{ $first + total!($($rest),*) }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable base: integer = 40\n"
        "\tvariable inc: Function(integer) returns integer = anonymous function "
        "[auto capture] (x: integer) returns integer => x + base\n"
        "\tvariable xs: integer[] = [1, -2, 3]\n"
        "\tprint(inc(2))\n"
        "\tprint(xs.map(anonymous function (x: integer) returns integer "
        "=> x + 1).filter(anonymous function (x: integer) returns "
        "boolean => x > 0).sum())\n"
        "\tprint(8 >> 1)\n"
        "\tprint(5 ^ 3)\n"
        "\tprint(total!(1, 2, 3))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n6\n4\n6\n6\n", result.output);
}
