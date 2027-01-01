#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: the cold collection methods paid the full
   generic dispatch for work that needs no walk. is_empty
   crossed into a JIT helper per call to read one count
   word - an order of magnitude over the inline len beside
   it - a clear of an already empty collection did the
   same to end the receiver temporary's ownership, and
   keys, values, entries, and elements took the generic
   dispatch's popped-argument copies, memory-cap root
   registration, and sort-guard chain on the VM and inside
   the JIT helper alike. is_empty now reads the live count
   in native code on x86-64 and ARM64, a clear with no used
   entries finishes there too (counts and live length
   settled, buckets already zero, so only the receiver
   release and the void result remain), and every cold
   method dispatches straight off the operand stack in the
   VM. Every shape the inline forms cannot finish with the
   helper's exact semantics - a queued finalizer, an active
   sort comparator, a copy-on-write clear whose empty clone
   the helper installs, a clear with used entries to
   release, a receiver release that would free - takes the
   general helper or the generic dispatch with the operands
   intact.
 *
 * The teeth are the JIT helper bound over a hot is_empty
   and empty-clear loop (the helper alone adds four calls
   per iteration there) and the generic-dispatch bound over
   a VM loop of every cold method (the generic dispatch
   alone adds six per iteration). Around them, exact
   behavior on the JIT and the VM: snapshots in insertion
   order across tombstones, is_empty through remove-all and
   clear, copy-on-write clear isolation, SHARED aliasing,
   set elements, a backed collection's snapshots and clear,
   and a sort comparator reading and clearing unrelated
   collections while a sort guard is active.
 */

static const char *behavior_source =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
    "\tprint(m.is_empty())\n"
    "\tm.clear()\n"
    "\tprint(m.is_empty())\n"
    "\tm.insert(\"b\", 2)\n"
    "\tm.insert(\"a\", 1)\n"
    "\tm.insert(\"c\", 3)\n"
    "\tprint(m.is_empty())\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\tprint(m.values() AT 0 + m.values() AT 1 + m.values() AT 2)\n"
    "\tprint(len(m.entries()))\n"
    "\tprint((m.entries() AT 1).0)\n"
    "\tprint((m.entries() AT 1).1)\n"
    "\tm.remove(\"b\")\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\tprint(m.is_empty())\n"
    "\tm.remove(\"a\")\n"
    "\tm.remove(\"c\")\n"
    "\tprint(m.is_empty())\n"
    "\tprint(len(m.keys()))\n"
    "\tm.clear()\n"
    "\tprint(m.is_empty())\n"
    "\tm.insert(\"x\", 9)\n"
    "\tprint(m.get(\"x\").value_or(-1))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF string TO integer = m\n"
    "\tcopy.clear()\n"
    "\tprint(copy.is_empty())\n"
    "\tprint(len(m))\n"
    "\tcopy.insert(\"y\", 10)\n"
    "\tprint(len(m))\n"
    "\tprint(copy.get(\"y\").value_or(-1))\n"
    "\tIMMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO integer = m.share()\n"
    "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO integer = shared\n"
    "\tprint(alias.is_empty())\n"
    "\talias.clear()\n"
    "\tprint(shared.is_empty())\n"
    "\talias.clear()\n"
    "\talias.insert(\"s\", 7)\n"
    "\tprint(shared.get(\"s\").value_or(-1))\n"
    "\tprint(len(m))\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF string = Set OF string {}\n"
    "\tprint(seen.is_empty())\n"
    "\tseen.clear()\n"
    "\tseen.add(\"one\")\n"
    "\tseen.add(\"two\")\n"
    "\tprint(seen.is_empty())\n"
    "\tprint(seen.elements().join(\"|\"))\n"
    "\tseen.remove(\"one\")\n"
    "\tseen.remove(\"two\")\n"
    "\tprint(seen.is_empty())\n"
    "\tprint(len(seen.elements()))\n"
    "\tseen.clear()\n"
    "\tseen.add(\"three\")\n"
    "\tprint(seen.elements().join(\"|\"))\n"
    "\tMUTABLE VALUE VARIABLE big: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 200:\n"
    "\t\tbig.insert(i, i * 2)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(big.keys()))\n"
    "\tprint(len(big.values()))\n"
    "\tprint(len(big.entries()))\n"
    "\tbig.clear()\n"
    "\tprint(big.is_empty())\n"
    "\tbig.insert(5, 50)\n"
    "\tprint(big.get(5).value_or(-1))\n"
    "\tprint(len(big))\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected =
    "true\n"
    "true\n"
    "false\n"
    "b|a|c\n"
    "6\n"
    "3\n"
    "a\n"
    "1\n"
    "a|c\n"
    "false\n"
    "true\n"
    "0\n"
    "true\n"
    "9\n"
    "true\n"
    "1\n"
    "1\n"
    "10\n"
    "false\n"
    "true\n"
    "7\n"
    "1\n"
    "true\n"
    "false\n"
    "one|two\n"
    "true\n"
    "0\n"
    "three\n"
    "200\n"
    "200\n"
    "200\n"
    "true\n"
    "50\n"
    "1\n"
    ;

void test_regression_264_map_cold_dispatch(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The JIT helper bound: 20000 iterations of map and set
       is_empty and empty clear add only warmup helpers over
       the same loop without the collection operations, where
       the per-operation helper alone added four calls per
       iteration. */
    {
        char message[160];
        RunResult baseline_loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult cold = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE seen: Set OF string = "
            "Set OF string {}\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tIF m.is_empty():\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tIF seen.is_empty():\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tm.clear()\n"
            "\t\tseen.clear()\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(m.is_empty())\n"
            "\tprint(seen.is_empty())\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, baseline_loop.status,
                                      baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, cold.status,
                                      cold.diagnostics);
        TEST_ASSERT_EQUAL_STRING("40000\ntrue\ntrue\n",
                                 cold.output);
        snprintf(message, sizeof message,
                 "cold collection loop added %zu JIT helpers "
                 "over the baseline loop",
                 cold.stats.jit_helper_calls -
                     baseline_loop.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            cold.stats.jit_helper_calls <=
                baseline_loop.stats.jit_helper_calls +
                    (size_t)2000,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The VM generic-dispatch bound: 2000 iterations of
       keys, values, entries, elements, is_empty, and an
       empty clear dispatch straight off the operand stack,
       where the generic dispatch alone counted six per
       iteration. */
    {
        char message[160];
        RunResult cold = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer "
            "{ \"a\": 1, \"b\": 2 }\n"
            "\tMUTABLE VALUE VARIABLE seen: Set OF integer = "
            "Set OF integer { 1, 2 }\n"
            "\tMUTABLE VALUE VARIABLE empty: Map OF string "
            "TO integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 2000:\n"
            "\t\tBIND total + len(m.keys()) TO total\n"
            "\t\tBIND total + len(m.values()) TO total\n"
            "\t\tBIND total + len(m.entries()) TO total\n"
            "\t\tBIND total + len(seen.elements()) TO total\n"
            "\t\tIF empty.is_empty():\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tempty.clear()\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, cold.status,
                                      cold.diagnostics);
        TEST_ASSERT_EQUAL_STRING("18000\n", cold.output);
        snprintf(message, sizeof message,
                 "cold collection loop took %zu generic "
                 "dispatches",
                 cold.stats.collection_generic_dispatches);
        TEST_ASSERT_TRUE_MESSAGE(
            cold.stats.collection_generic_dispatches <=
                (size_t)10,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* A sort comparator reading snapshots and clearing an
       unrelated map while a sort guard is active takes the
       generic dispatch and succeeds, on the JIT and on the
       VM. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult sorted = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer "
            "= ARRAY 3, 1, 2 END\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer "
            "{ \"during\": 1 }\n"
            "\tMUTABLE VALUE VARIABLE done: boolean = "
            "FALSE\n"
            "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
            "VALUE m, MUTABLE VALUE done (IMMUTABLE VALUE "
            "a: integer, IMMUTABLE VALUE b: integer) "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tIF NOT done:\n"
            "\t\t\tBIND TRUE TO done\n"
            "\t\t\tprint(len(m.keys()))\n"
            "\t\t\tprint(m.is_empty())\n"
            "\t\t\tm.clear()\n"
            "\t\t\tprint(m.is_empty())\n"
            "\t\tEND\n"
            "\t\tRETURN a - b\n"
            "\tEND)\n"
            "\tprint(xs AT 0)\n"
            "\tprint(xs AT 2)\n"
            "\tprint(len(m))\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, sorted.status,
                                      sorted.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1\nfalse\ntrue\n1\n3\n0\n",
                                 sorted.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
