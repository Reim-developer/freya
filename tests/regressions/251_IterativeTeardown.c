#include <string.h>

#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: releasing a value nested 200,000 containers
   deep recursed once per level in freya_value_release_slow
   and segfaulted on C stack overflow, even though the chain
   was built iteratively in a loop. The cycle collector had
   the same defect twice over: marking descended recursively
   through struct, tuple, and enum contents, and releasing
   garbage contents recursed the same way, so a deep tuple
   chain stored inside a collected cycle segfaulted before
   or during collection. Teardown, edge marking, and garbage
   contents now run on explicit heap worklists. The order is
   unchanged: children release in reverse construction order
   (queued generator finalizers drain newest first, as the
   tagged generators below pin), storage pools only after
   its children, a shared child is torn down only when its
   last incoming edge releases, and a cycle is reclaimed by
   the collector with every live object accounted for. The
   teeth are the depth: without the worklists the chain
   program and the collected tuple chain segfault instead
   of printing and returning to the live-object baseline. */

#define CHAIN_DEPTH 200000

static void expect_both(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "jit run leaked");
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, vm.status, vm.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, vm.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "vm run leaked");
}

void test_regression_251_iterative_teardown(void) {
    /* A deep tuple chain inside a self-referential cycle:
       marking must descend the tuples to find their edges
       and the contents walk must pool every tuple, all
       without C recursion. The string at the bottom is
       released by the contents walk, the cycle array by
       the collector itself. */
    {
        size_t baseline = freya_runtime_live_objects();
        size_t collected_before =
            freya_gc_cycle_objects_collected();
        FreyaValue chain = freya_value_string("bottom", 6);
        FreyaValue cycle;
        size_t i;
        for (i = 0; i < CHAIN_DEPTH; i++) {
            FreyaValue tuple = freya_value_tuple(1);
            tuple.tuple_fields[0] = chain;
            chain = tuple;
        }
        cycle = freya_value_array(2);
        cycle.array->items[0] = freya_value_retain(cycle);
        cycle.array->items[1] = chain;
        freya_value_release(cycle);
        freya_gc_collect();
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "collected deep cycle leaked");
        TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() >
                         collected_before);
    }

    /* Shared identity: one array reached through two edges
       of a dropped parent and one external edge survives the
       parent teardown with its contents intact, and is torn
       down only at its last release. */
    {
        size_t baseline = freya_runtime_live_objects();
        FreyaValue shared = freya_value_array(1);
        FreyaValue parent;
        shared.array->items[0] = freya_value_string("kept", 4);
        parent = freya_value_array(2);
        parent.array->items[0] = freya_value_retain(shared);
        parent.array->items[1] = freya_value_retain(shared);
        freya_value_release(parent);
        TEST_ASSERT_EQUAL_UINT(1, shared.array->refcount);
        TEST_ASSERT_EQUAL_STRING(
            "kept", shared.array->items[0].string->data);
        freya_value_release(shared);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "shared teardown leaked");
    }

    /* The chain a program builds in a loop, 200,000 nodes
       deep through a shared-array field, dropped at once.
       The tail reference still names the deepest node after
       the head drop: the cascade frees every shell above it
       and the referenced copy survives. */
    expect_both(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE head: Node = NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 0)\n"
        "\tMUTABLE REFERENCE VARIABLE tail: Node = head\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 1\n"
        "\tWHILE i LESS THAN 200000:\n"
        "\t\ttail.items.push(NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i))\n"
        "\t\tBIND tail.items AT 0 TO tail\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(tail.value)\n"
        "\tBIND NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: -1) TO head\n"
        "\tprint(head.value)\n"
        "\tprint(tail.value)\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        "199999\n-1\n199999\ndone\n");

    /* Finalizer order: dropping a container of suspended
       generators enqueues their cleanups in reverse
       construction order, exactly as locals release. */
    expect_both(
        "PRIVATE GENERATOR FUNCTION tagged(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tDEFER print(\"cleanup \" + name)\n"
        "\tYIELD 1\n"
        "\tYIELD 2\n"
        "END FUNCTION tagged\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF (Iterator OF integer) = ARRAY tagged(\"a\"), tagged(\"b\"), tagged(\"c\") END\n"
        "\tprint((xs AT 0).take(1).sum() + (xs AT 1).take(1).sum() + (xs AT 2).take(1).sum())\n"
        "\tBIND ARRAY END TO xs\n"
        "\tprint(\"dropped\")\n"
        "END FUNCTION main\n",
        "3\ncleanup c\ncleanup b\ncleanup a\ndropped\n");

    /* A self-referential cycle still collects: the node is
       stored into its own shared array and the last external
       reference goes away at scope exit. */
    expect_both(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
        "\t\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND nodes TO nodes AT 0.items\n"
        "\t\tBIND total + nodes AT 0.items AT 0.value TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "499500\n");
}
