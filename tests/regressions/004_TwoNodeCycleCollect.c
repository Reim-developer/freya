#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: collecting a two-node cycle freed the first white array
   before the second white array's contents processing read its
   collector color, a use-after-free. Collection must release every
   white array's contents before freeing any white array. */
void test_regression_004_two_node_cycle_collect(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
        "\tMUTABLE VALUE VARIABLE b: SHARED ARRAY OF Node = ARRAY NEW Node(items: a, value: 2) END AS SHARED ARRAY OF Node\n"
        "\tBIND b TO a AT 0.items\n"
        "\tprint(a AT 0.items AT 0.value)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n", result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "two-node cycle leaked");
}
