#include "unity.h"
#include "../test_util.h"

/* Regression: a class constructor with a malformed unnamed
   parameter reached constructor synthesis with a NULL parameter
   name and crashed in strcmp instead of reporting the parse
   error. Found by the libFuzzer front-end smoke run. */
void test_regression_017_class_init_unnamed_param(void) {
    RunResult result = run_source(
        "private class Counter:\n"
        "\tprivate field n: integer\n"
        "\tpublic constructor(: integer):\n"
        "\t\tself.n = 1\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
}
