#include "../test_util.h"
#include "unity.h"

/* Regression: an extern parameter without a type annotation
   left its type NULL, and the extern signature validation
   dereferenced it while counting float parameters, crashing
   the checker instead of reporting the missing annotation.
   Found by the libFuzzer front end. */

void test_regression_096_extern_missing_param_type(void) {
    RunResult result = run_source(
        "PRIVATE UNSAFE FOREIGN FUNCTION f(IMMUTABLE VALUE x) RETURNS IMMUTABLE VALUE integer FROM LIBRARY \"c\" SYMBOL \"f\"\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics,
               "missing type annotation for parameter 'x'"),
        result.diagnostics);
}
