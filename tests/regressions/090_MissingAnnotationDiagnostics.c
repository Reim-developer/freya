#include "../test_util.h"
#include "unity.h"

/* Regression: a missing type annotation was either a bare
   cannot-infer message or accepted silently. Every annotation
   site now reports the expected annotation, the found value
   type when known, a caret label, and a concrete help line. */
void test_regression_090_missing_annotation_diagnostics(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable x = 1\n"
        "\tprint(x)\n"
        "end\n");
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
        result.diagnostics, "= help: write 'variable x: integer = value'"));

    result = run_source(
        "private function f(x) returns integer:\n"
        "\treturn x\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for parameter 'x'"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "= help: write 'x: type'"));

    result = run_source(
        "private function f(x: integer):\n"
        "\treturn x\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "missing return type annotation"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "expected an explicit 'returns type'"));

    result = run_source(
        "private function main() returns void:\n"
        "\tfor i in 0..3:\n"
        "\t\tprint(i)\n"
        "\tend\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for loop variable 'i'"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: write 'for i: integer in iterable:'"));

    result = run_source(
        "private constant LIMIT = 3\n"
        "private function main() returns void:\n"
        "\tprint(LIMIT)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "missing type annotation for constant 'LIMIT'"));
}
