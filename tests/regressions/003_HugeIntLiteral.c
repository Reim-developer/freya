#include "unity.h"
#include "../test_util.h"

/* Regression: an integer literal beyond int64 range was silently clamped
   because strtoll ERANGE was not checked. */
void test_regression_003_huge_integer_literal(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(99999999999999999999999999)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "too large"));
}
