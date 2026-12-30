#include "../test_util.h"
#include "unity.h"

/* Regression: range was looser than membership and equality, so
   3 in 1..4 grouped as (3 in 1)..4 and r == 2..5 as (r == 2)..5. */
void test_regression_009_range_membership_grouping(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(3 IN 1..4)\n"
        "\tIMMUTABLE VALUE VARIABLE r: range = 2..5\n"
        "\tprint(r EQUAL 2..5)\n"
        "\tprint(2..5 EQUAL r)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\ntrue\n", result.output);
}
