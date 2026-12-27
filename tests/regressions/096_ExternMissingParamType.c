#include "../test_util.h"
#include "unity.h"

/* Regression: an extern parameter without a type annotation
   left its type NULL, and the extern signature validation
   dereferenced it while counting float parameters, crashing
   the checker instead of reporting the missing annotation.
   Found by the libFuzzer front end. */

void test_regression_096_extern_missing_param_type(void) {
    RunResult result = run_source(
        "private unsafe foreign function f(x) returns integer from library \"c\" "
        "symbol \"f\"\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics,
               "missing type annotation for parameter 'x'"),
        result.diagnostics);
}
