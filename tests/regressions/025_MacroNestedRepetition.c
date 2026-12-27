#include "unity.h"
#include "../test_util.h"

/* Regression: a transcriber repetition whose variable is bound
   only inside a nested repetition computed zero iterations, so
   the grid pattern expanded to an empty array. The outer count
   comes from the largest outer repetition index among captures
   at any greater depth. */
void test_regression_025_macro_nested_repetition(void) {
    RunResult result = run_source(
        "private macro_rules! grid:\n"
        "\t($([$($e:expr),*]),*) => { [$([$($e),*]),*] }\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable rows: integer[][] = grid!([1, 2], [3, 4, 5])\n"
        "\tprint(len(rows))\n"
        "\tprint(rows[0][1] + rows[1][2])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n7\n", result.output);
}
