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
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD table: Map OF string TO (SHARED ARRAY OF Node)\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node( items: ARRAY END AS SHARED ARRAY OF Node, table: Map OF string TO (SHARED ARRAY OF Node) {}, value: 7 ) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tprint(nodes AT 0.items AT 0.value)\n"
        "\tBIND ARRAY END AS SHARED ARRAY OF Node TO nodes AT 0.items\n"
        "\tprint(nodes AT 0.value)\n"
        "\tnodes AT 0.table.insert(\"self\", nodes)\n"
        "\tprint(nodes AT 0.table AT \"self\" AT 0.value)\n"
        "\tnodes AT 0.table.clear()\n"
        "\tprint(nodes AT 0.value)\n"
        "\tprint(len(nodes AT 0.table))\n"
        "END FUNCTION main\n";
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
