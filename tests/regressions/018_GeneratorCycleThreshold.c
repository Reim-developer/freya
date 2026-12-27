#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: overwriting a heap slot released the old value before
   the slot was updated. With the root threshold at 1, collection ran
   synchronously inside that release while the stale slot still held
   the cycle edge, so trial deletion subtracted the edge twice and
   collected a cycle that was still live through a generator local.
   The generator must yield the live value before and after the
   overwrite, with the JIT on and off, and leak nothing. */
void test_regression_018_generator_cycle_threshold(void) {
    const char *source =
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private generator function live_cycle() returns Iterator<integer>:\n"
        "\tmutable variable nodes: Node[] = [new Node(items: [], value: 7)]\n"
        "\tnodes[0].items = nodes\n"
        "\tyield nodes[0].items[0].value\n"
        "\tnodes[0].items = []\n"
        "\tyield nodes[0].value\n"
        "\tnodes[0].items = nodes\n"
        "\tyield nodes[0].items[0].items[0].value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(live_cycle().sum())\n"
        "end\n";
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult jit = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 1);
    freya_gc_set_root_threshold(previous);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("21\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status, plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING("21\n", plain.output);
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "live generator cycle leaked or "
                                   "was collected early");
}
