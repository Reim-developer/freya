#include "unity.h"
#include "../test_util.h"

/* Regression: quote construction tokens for integer and float
   literals carried text pointing into a stack buffer in the
   evaluator, so the assembled macro program read freed stack
   bytes and rejected the literal (or worse, accepted a wrong
   one). Literal text in synthesized tokens is arena-owned. */
void test_regression_030_quote_literal_text(void) {
    RunResult result = run_source(
        "private comptime function triple(node: Ast) returns Ast:\n"
        "\treturn quote($(node) * 3)\n"
        "end\n"
        "private macro scaled(node: ast) returns ast:\n"
        "\treturn triple(node)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(scaled!(14))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
