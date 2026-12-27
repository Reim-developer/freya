#include "unity.h"
#include "../test_util.h"

/* Regression: a string token carried through a macro as
   token nodes was re-quoted without doubling '{', so the
   spelling re-lexed as interpolation and the expansion
   failed with "not one token" instead of preserving the
   literal. Control bytes were emitted raw for the same
   reason. The lambda argument takes the token path because
   a lambda is not a structured Ast expression. */
void test_regression_082_macro_token_string_spelling(void) {
    RunResult result = run_source(
        "PRIVATE MACRO identity(node: AST) RETURNS AST:\n"
        "\tRETURN node\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE f: Function() RETURNS string = identity!(ANONYMOUS FUNCTION () RETURNS string THEN \"a{{b\\u{1}c\")\n"
        "\tprint(len(f()))\n"
        "\tprint(f())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("5\na{b\001c\n", result.output);
}
