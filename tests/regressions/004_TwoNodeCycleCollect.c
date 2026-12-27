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
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: Node[] = [new Node(items: [], value: 1)]\n"
        "\tmutable variable b: Node[] = [new Node(items: a, value: 2)]\n"
        "\ta[0].items = b\n"
        "\tprint(a[0].items[0].value)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n", result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "two-node cycle leaked");
}
