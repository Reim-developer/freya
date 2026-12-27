#include "unity.h"
#include "../test_util.h"

/* Regression: quote construction tokens for integer and float
   literals carried text pointing into a stack buffer in the
   evaluator, so the assembled macro program read freed stack
   bytes and rejected the literal (or worse, accepted a wrong
   one). Literal text in synthesized tokens is arena-owned. */
void test_regression_030_quote_literal_text(void) {
    RunResult result = run_source(
        "PRIVATE COMPTIME FUNCTION triple(node: Ast) RETURNS Ast:\n"
        "\tRETURN quote($(node) * 3)\n"
        "END FUNCTION triple\n"
        "PRIVATE MACRO scaled(node: AST) RETURNS AST:\n"
        "\tRETURN triple(node)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(scaled!(14))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
