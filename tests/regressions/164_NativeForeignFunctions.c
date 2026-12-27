#include "unity.h"
#include "../test_util.h"

/* Regression: the bodyless declarations are native function
   (embedder-registered) and foreign function (library
   symbol with a mandatory library clause and an optional
   symbol rename). The host and extern spellings are plain
   errors, a missing library clause is a compile error, and
   calling an unregistered native function is a runtime
   error naming it. On the previous surface the accepted
   program did not parse. */

void test_regression_164_native_foreign_functions(void) {
    expect_output(
        "private foreign function strlen(s: string) returns u64"
        " from library \"c\"\n"
        "private unsafe foreign function c_strlen(s: string)"
        " returns u64 from library \"c\" symbol \"strlen\"\n"
        "private function main() returns void:\n"
        "\tprint(unsafe strlen(\"hello\"))\n"
        "\tprint(unsafe c_strlen(\"freya\"))\n"
        "end\n",
        "5\n5\n");

    {
        RunResult result = run_source(
            "private native function add(x: integer, y: integer)"
            " returns integer\n"
            "private function main() returns void:\n"
            "\tprint(add(20, 22))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics,
                   "native function is not registered"),
            result.diagnostics);
    }
    {
        /* Missing library clause. */
        RunResult result = run_source(
            "private foreign function labs(x: integer)"
            " returns integer\n"
            "private function main() returns void:\n"
            "\tprint(unsafe labs(-1))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "library clause"),
            result.diagnostics);
    }
    {
        RunResult result = run_source(
            "private host function add(x: integer, y: integer)"
            " returns integer\n"
            "private function main() returns void:\n"
            "\tprint(add(1, 2))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
    {
        RunResult result = run_source(
            "private unsafe extern function labs(x: integer)"
            " returns integer from \"c\" symbol \"labs\"\n"
            "private function main() returns void:\n"
            "\tprint(unsafe labs(-1))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
}
