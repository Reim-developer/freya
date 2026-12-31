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
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE GENERATOR FUNCTION live_cycle() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 7) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tYIELD nodes AT 0.items AT 0.value\n"
        "\tBIND ARRAY END AS SHARED ARRAY OF Node TO nodes AT 0.items\n"
        "\tYIELD nodes AT 0.value\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tYIELD nodes AT 0.items AT 0.items AT 0.value\n"
        "END FUNCTION live_cycle\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(live_cycle().sum())\n"
        "END FUNCTION main\n";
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
