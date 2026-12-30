#include "../test_util.h"
#include "unity.h"

/* Regression: a core method called with the wrong arity left the
   result type NULL, and the enclosing print dereferenced it.
   Found by libFuzzer over the core example seed. */
void test_regression_012_core_method_arity(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(Some(1).value_or())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "expects 1 argument"));
}
