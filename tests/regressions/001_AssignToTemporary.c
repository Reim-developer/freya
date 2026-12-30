#include "unity.h"
#include "../test_util.h"

/* Regression: assigning to a field of a function-call result reached the
   interpreter and failed at runtime; it must be a type error so nothing
   executes. */
void test_regression_001_assign_to_temporary(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE P:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE P\n"
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE P:\n"
        "\tRETURN NEW P(x: 1)\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"before\")\n"
        "\tBIND 2 TO make().x\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "must start from a VARIABLE"));
}
