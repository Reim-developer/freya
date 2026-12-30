#include "../test_util.h"
#include "unity.h"

/* Regression: an adapter over a user iterator crashed the compiler,
   which read the next-method name from the receiver expression
   instead of the method-call expression that recorded it. */
void test_regression_010_user_iterator_adapter(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Naturals:\n"
        "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
        "END STRUCTURE Naturals\n"
        "IMPLEMENT Iterator OF integer FOR Naturals:\n"
        "\tPUBLIC FUNCTION next(MUTABLE VALUE SELF: Naturals) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tIMMUTABLE VALUE VARIABLE value: integer = SELF.current\n"
        "\t\tBIND SELF.current + 1 TO SELF.current\n"
        "\t\tRETURN Some(value)\n"
        "\tEND FUNCTION next\n"
        "END IMPLEMENT Naturals\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE naturals: Naturals = NEW Naturals(current: 10)\n"
        "\tprint(naturals.take(3).sum())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("33\n", result.output);
}
