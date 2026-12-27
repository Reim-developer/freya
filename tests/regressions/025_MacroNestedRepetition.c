#include "unity.h"
#include "../test_util.h"

/* Regression: a transcriber repetition whose variable is bound
   only inside a nested repetition computed zero iterations, so
   the grid pattern expanded to an empty array. The outer count
   comes from the largest outer repetition index among captures
   at any greater depth. */
void test_regression_025_macro_nested_repetition(void) {
    RunResult result = run_source(
        "PRIVATE MACRO_RULES! grid:\n"
        "\t($(ARRAY $($e:EXPR),* END),*) THEN { ARRAY $(ARRAY $($e),* END),* END }\n"
        "END MACRO_RULES grid\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE rows: ARRAY OF (ARRAY OF integer) = grid!(ARRAY 1, 2 END, ARRAY 3, 4, 5 END)\n"
        "\tprint(len(rows))\n"
        "\tprint(rows AT 0 AT 1 + rows AT 1 AT 2)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n7\n", result.output);
}
