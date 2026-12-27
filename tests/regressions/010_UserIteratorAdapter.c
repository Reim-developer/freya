#include "../test_util.h"
#include "unity.h"

/* Regression: an adapter over a user iterator crashed the compiler,
   which read the next-method name from the receiver expression
   instead of the method-call expression that recorded it. */
void test_regression_010_user_iterator_adapter(void) {
    RunResult result = run_source(
        "private structure Naturals:\n"
        "\tpublic field current: integer\n"
        "end\n"
        "implement Iterator<integer> for Naturals:\n"
        "\tpublic function next(mutable variable self: Naturals) returns Option<integer>:\n"
        "\t\tvariable value: integer = self.current\n"
        "\t\tself.current += 1\n"
        "\t\treturn Some(value)\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable naturals: Naturals = new Naturals(current: 10)\n"
        "\tprint(naturals.take(3).sum())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("33\n", result.output);
}
