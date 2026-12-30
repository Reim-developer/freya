#include "unity.h"
#include "../test_util.h"

/* Regression: a class constructor with a malformed unnamed
   parameter reached constructor synthesis with a NULL parameter
   name and crashed in strcmp instead of reporting the parse
   error. Found by the libFuzzer front-end smoke run. */
void test_regression_017_class_init_unnamed_param(void) {
    RunResult result = run_source(
        "PRIVATE CLASS Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(: integer):\n"
        "\t\tBIND 1 TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
}
