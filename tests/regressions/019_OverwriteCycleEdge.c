#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: overwriting a cycle edge released the old value while
   the heap slot still held it. With the root threshold at 1,
   collection ran synchronously inside that release, trial deletion
   subtracted the stale edge a second time, and a cycle still live
   through a local was collected. Both shapes must keep the live
   value readable after the overwrite and leak nothing: a direct
   self edge overwritten through a path store, and a cycle through
   a map cleared from inside the cycle. */
void test_regression_019_overwrite_cycle_edge(void) {
    const char *source =
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field table: Map<string, Node[]>\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable nodes: Node[] = [new Node( items: [], "
        "table: Map<string, Node[]> {}, value: 7 )]\n"
        "\tnodes[0].items = nodes\n"
        "\tprint(nodes[0].items[0].value)\n"
        "\tnodes[0].items = []\n"
        "\tprint(nodes[0].value)\n"
        "\tnodes[0].table.insert(\"self\", nodes)\n"
        "\tprint(nodes[0].table[\"self\"][0].value)\n"
        "\tnodes[0].table.clear()\n"
        "\tprint(nodes[0].value)\n"
        "\tprint(len(nodes[0].table))\n"
        "end\n";
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult jit = run_source_options(source, 1, 1);
    RunResult plain = run_source_options(source, 0, 1);
    freya_gc_set_root_threshold(previous);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7\n7\n7\n7\n0\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status, plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7\n7\n7\n7\n0\n", plain.output);
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "live cycle leaked or was "
                                   "collected early");
}
