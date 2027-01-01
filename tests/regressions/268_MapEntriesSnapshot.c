#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a map entries() snapshot allocated one tuple
   field array per entry on top of the result array, so a
   64-entry snapshot was 65 heap objects built and torn down
   per call. Every tuple's fields now share one slab
   allocation behind the array - two heap objects however
   many entries the snapshot holds - and a tuple that moves
   out of the array keeps the slab alive through its own
   release, the last sibling pooling it. A retained tuple
   copy owns private field storage, as any tuple copy does,
   and tuple and structure teardown releases leaf fields
   inline instead of pushing a worklist frame per tuple.
 *
 * The teeth are the allocation bound over an entries loop
 * on a 64-entry map: the per-entry tuples allocated well
 * over a hundred thousand heap objects where the slab
 * allocates two per iteration. Around it, exact behavior
 * on the VM and the JIT: empty and populated snapshots in
 * insertion order, a popped tuple outliving its array, a
 * retained tuple across map mutation, a comparator sort
 * swapping slab tuples, tombstoned survivors, wide
 * structure and nested map values, a SHARED value still
 * aliasing through the snapshot, and a cycle closing
 * through a slab tuple, collected with no leak. */

static const char *behavior_source =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Holder\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD entries: ARRAY OF (string, Node)\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE empty: Map OF string TO integer = Map OF string TO integer {}\n"
    "\tprint(len(empty.entries()))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"b\": 2, \"a\": 1, \"c\": 3 }\n"
    "\tIMMUTABLE VALUE VARIABLE es: ARRAY OF (string, integer) = m.entries()\n"
    "\tprint(len(es))\n"
    "\tprint((es AT 0).0)\n"
    "\tprint((es AT 0).1)\n"
    "\tprint((es AT 2).0)\n"
    "\tprint((es AT 2).1)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE popped: ARRAY OF (string, integer) = m.entries()\n"
    "\tIMMUTABLE VALUE VARIABLE last: (string, integer) = popped.pop().value_or((\"none\", -1))\n"
    "\tprint(last.0)\n"
    "\tprint(last.1)\n"
    "\tprint(len(popped))\n"
    "\tBIND ARRAY END TO popped\n"
    "\tprint(last.0)\n"
    "\tprint(last.1)\n"
    "\n"
    "\tIMMUTABLE VALUE VARIABLE kept: (string, integer) = es AT 1\n"
    "\tm.insert(\"a\", 99)\n"
    "\tm.remove(\"b\")\n"
    "\tprint(kept.0)\n"
    "\tprint(kept.1)\n"
    "\tprint(len(m.entries()))\n"
    "\tprint((m.entries() AT 0).0)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE sorted: ARRAY OF (string, integer) = Map OF string TO integer { \"a\": 1, \"b\": 3, \"c\": 2 }.entries()\n"
    "\tsorted.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: (string, integer), IMMUTABLE VALUE y: (string, integer)) RETURNS IMMUTABLE VALUE integer THEN y.1 - x.1)\n"
    "\tprint((sorted AT 0).0)\n"
    "\tprint((sorted AT 2).0)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE tomb: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\ttomb.insert(i, i * 2)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\n"
    "\tBIND 0 TO i\n"
    "\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\tIF i % 2 EQUAL 0:\n"
    "\t\t\ttomb.remove(i)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\n"
    "\tIMMUTABLE VALUE VARIABLE survivors: ARRAY OF (integer, integer) = tomb.entries()\n"
    "\tprint(len(survivors))\n"
    "\tprint((survivors AT 0).0)\n"
    "\tprint((survivors AT 31).0)\n"
    "\tprint((survivors AT 31).1)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE wide: Map OF string TO Point = Map OF string TO Point {}\n"
    "\twide.insert(\"p\", NEW Point(x: 3, y: 4))\n"
    "\twide.insert(\"q\", NEW Point(x: 5, y: 6))\n"
    "\tIMMUTABLE VALUE VARIABLE points: ARRAY OF (string, Point) = wide.entries()\n"
    "\tprint((points AT 0).1.x + (points AT 1).1.y)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE nested: Map OF string TO (Map OF string TO integer) = Map OF string TO (Map OF string TO integer) {}\n"
    "\tnested.insert(\"inner\", Map OF string TO integer { \"x\": 7 })\n"
    "\tIMMUTABLE VALUE VARIABLE inners: ARRAY OF (string, Map OF string TO integer) = nested.entries()\n"
    "\tprint((inners AT 0).1.get(\"x\").value_or(-1))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared_values: Map OF string TO (SHARED ARRAY OF integer) = Map OF string TO (SHARED ARRAY OF integer) {}\n"
    "\tMUTABLE VALUE VARIABLE shared_xs: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tshared_values.insert(\"xs\", shared_xs)\n"
    "\tIMMUTABLE VALUE VARIABLE shared_entries: ARRAY OF (string, SHARED ARRAY OF integer) = shared_values.entries()\n"
    "\t(shared_entries AT 0).1.push(3)\n"
    "\tprint(len(shared_xs))\n"
    "\tprint(shared_xs AT 2)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE nodes: Map OF string TO Node = Map OF string TO Node {}\n"
    "\tMUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Holder = ARRAY END AS SHARED ARRAY OF Holder\n"
    "\tnodes.insert(\"n\", NEW Node(items: cycle_xs, value: 42))\n"
    "\tIMMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(entries: nodes.entries())\n"
    "\tcycle_xs.push(holder)\n"
    "\tprint(((cycle_xs AT 0).entries AT 0).1.value)\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected =
    "0\n"
    "3\n"
    "b\n"
    "2\n"
    "c\n"
    "3\n"
    "c\n"
    "3\n"
    "2\n"
    "c\n"
    "3\n"
    "a\n"
    "1\n"
    "2\n"
    "a\n"
    "b\n"
    "a\n"
    "32\n"
    "1\n"
    "63\n"
    "126\n"
    "9\n"
    "7\n"
    "3\n"
    "3\n"
    "42\n";

void test_regression_268_map_entries_snapshot(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, behavior.status, behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The allocation bound: 2000 entries snapshots of a
       64-entry map allocate the array and the slab per
       iteration, where a tuple allocation per entry
       allocated 65 heap objects per iteration. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t allocations_before =
            freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 64:\n"
            "\t\tm.insert(\"key{i}\", i)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 2000:\n"
            "\t\tIMMUTABLE VALUE VARIABLE es: ARRAY OF "
            "(string, integer) = m.entries()\n"
            "\t\tBIND total + len(es) + (es AT 0).1 + "
            "(es AT 63).1 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() -
            allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("254000\n", loop.output);
        snprintf(message, sizeof message,
                 "entries loop allocated %zu heap objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)5000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
