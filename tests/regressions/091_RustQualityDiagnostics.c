#include "../test_util.h"
#include "unity.h"

/* Regression: diagnostic classes outside the caret-diagnostic
   core rendered without a label, help, or class code. Lexer,
   parser, checker, constructor, and runtime diagnostics all
   carry a code, caret label, and help line. */
void test_regression_091_rust_quality_diagnostics(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable x: integer = \"three\"\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0401]"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "expected integer"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "found string"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "= help:"));

    result = run_source(
        "private enumeration Shape:\n"
        "\tCircle(float)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable s: Shape = new Shape(1.0)\n"
        "\tprint(s)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0801]"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "is an enumeration and has no constructor"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "construct a variant instead"));

    result = run_source(
        "private function main() returns void:\n"
        "\tprint(1 / 0)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E1001]"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "division by zero"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "arithmetic error"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "= help:"));
}
