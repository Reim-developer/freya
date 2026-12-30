#include "../test_util.h"
#include "unity.h"

/* Regression: a missing type annotation was either a bare
   cannot-infer message or accepted silently. Every annotation
   site now reports the expected annotation, the found value
   type when known, a caret label, and a concrete help line. */
void test_regression_090_missing_annotation_diagnostics(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0408]"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for variable 'x': expected an "
        "explicit type annotation, found an unannotated value of "
        "type integer"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "^ missing type annotation"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: write 'IMMUTABLE VALUE VARIABLE x: integer = value'"));

    result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for parameter 'x'"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "= help: write 'IMMUTABLE VALUE x: TYPE'"));

    result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: integer):\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "missing return type annotation"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "expected an explicit 'RETURNS IMMUTABLE VALUE TYPE'"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR IMMUTABLE VALUE i IN 0..3:\n"
        "\t\tprint(i)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for loop variable 'i'"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: write 'FOR IMMUTABLE VALUE i: integer IN iterable:'"));

    result = run_source(
        "PRIVATE IMMUTABLE VALUE CONSTANT LIMIT = 3\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(LIMIT)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for constant 'LIMIT'"));
}
