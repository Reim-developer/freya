#include "../test_util.h"
#include "unity.h"

/* Regression: an adapter over a user iterator crashed the compiler,
   which read the next-method name from the receiver expression
   instead of the method-call expression that recorded it. */
void test_regression_010_user_iterator_adapter(void) {
    RunResult result = run_source(
        "private struct Naturals:\n"
        "\tpublic current: int\n"
        "end\n"
        "impl Iterator<int> for Naturals:\n"
        "\tpublic function next(mutable var self: Naturals) -> Option<int>:\n"
        "\t\tvar value: int = self.current\n"
        "\t\tself.current += 1\n"
        "\t\treturn Some(value)\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var naturals: Naturals = Naturals { current: 10 }\n"
        "\tprint(naturals.take(3).sum())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("33\n", result.output);
}
