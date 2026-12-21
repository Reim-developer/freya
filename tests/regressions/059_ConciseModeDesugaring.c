#include "unity.h"
#include "../test_util.h"

/* Regression: concise mode must desugar to the ordinary typed
   AST with no new runtime semantics. The composition chain
   map (+1) >> filter (>0) >> sum once failed to type-check
   because each prelude stage feeds an Iterator to the next
   while the partial-application lambda was typed over an
   array; the beta-reduction to method calls is what makes
   the chain compose. The formatter must also preserve
   adjacency, which is semantic in concise files: f (x) is
   juxtaposition and f(x) is an ordinary call. */
void test_regression_059_concise_mode_desugaring(void) {
    RunResult result = run_source(
        "enable: concise;\n"
        "\n"
        "solve = map (+1) >> filter (>0) >> sum\n"
        "main = print $ solve [1, -2, 3]\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("6\n", result.output);

    result = run_source(
        "enable: concise;\n"
        "\n"
        "unwrap_or d (Some x) = x\n"
        "unwrap_or d None = d\n"
        "main = print $ unwrap_or 0 (Some 41)\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("41\n", result.output);

    /* Without the header the same equation shape is rejected,
       so concise syntax never appears by accident. */
    result = run_source("main = print 1\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}
