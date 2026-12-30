#include "../test_util.h"
#include "unity.h"

/* Regression: diagnostic classes outside the caret-diagnostic
   core rendered without a label, help, or class code. Lexer,
   parser, checker, constructor, and runtime diagnostics all
   carry a code, caret label, and help line. */
void test_regression_091_rust_quality_diagnostics(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = \"three\"\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0401]"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "expected integer"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "found string"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "= help:"));

    result = run_source(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: Shape = NEW Shape(1.0)\n"
        "\tprint(s)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0801]"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "is an enumeration and has no constructor"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "construct a variant instead"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1 / 0)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E1001]"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "division by zero"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "arithmetic error"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "= help:"));
}
