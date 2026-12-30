#include "unity.h"
#include "../test_util.h"

/* Regression: string literals containing \0 were truncated at the NUL
   because the interpreter measured them with strlen. */
void test_regression_002_string_embedded_nul(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(len(\"a\\0b\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n", result.output);
}
