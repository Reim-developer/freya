#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: tearing down a container of nested bare
   containers - an array of arrays, a map of arrays, a
   structure holding a bare array, an enumeration over
   one - walked every nested container through the release
   worklist, a frame loop iteration and a container entry
   per level, although a bare array, map, or set at its
   last owner releases in the same depth-first order
   inline. The bulk teardown now attempts each item in a
   single pass with no pre-scan: children in reverse,
   storage pooled after its children, a suffix released
   inline and the unreleased prefix handed to the frame
   walk through pending frames below the parent frame, so
   order, pooling, cycle-root buffering, collection, and
   finalizer extraction match the frame walk child for
   child. Only a bare container at its last owner, black
   or purple, with no pointer first item descends, a
   buffered possible root leaving the roots buffer at the
   same point the frame walk removes it; a SHARED shell,
   an aliased container, and
   every other array-like kind keep their exact frame-walk
   points.
 *
 * The teeth are the bulk bounds over teardown loops on a
   64-element nested array and a 64-element array of
   structures holding bare arrays: the frame walk counted
   only the inner scalar items it bulked, where the
   attempt also counts every outer item, structure field,
   and nested container it releases inline. Around them,
   exact behavior on the VM and the JIT: nested arrays,
   maps, sets, tuples, and enumerations, an aliased inner
   array kept alive, a buffered inner array at its last
   owner, SHARED arrays in structures and enumerations, a
   thousand-deep chain past the bulk depth bound,
   generators inside structures whose cleanups drain
   newest first, and a cycle closing through a map, all
   with no heap leak. */

static const char *behavior_source =
    "PRIVATE STRUCTURE Bag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE Bag\n"
    "\n"
    "PRIVATE STRUCTURE SharedBag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE SharedBag\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tRow(ARRAY OF integer)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE outer: ARRAY OF (ARRAY OF integer) = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\tMUTABLE VALUE VARIABLE inner: ARRAY OF integer = ARRAY END\n"
    "\t\tMUTABLE VALUE VARIABLE j: integer = 0\n"
    "\t\tWHILE j LESS THAN 32:\n"
    "\t\t\tinner.push(i + j)\n"
    "\t\t\tBIND j + 1 TO j\n"
    "\t\tEND\n"
    "\t\touter.push(inner)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(outer))\n"
    "\tprint((outer AT 63) AT 31)\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF string TO (ARRAY OF string) = Map OF string TO (ARRAY OF string) {}\n"
    "\trows.insert(\"a\", ARRAY \"x\", \"y\" END)\n"
    "\trows.insert(\"b\", ARRAY \"z\" END)\n"
    "\tprint(len(rows))\n"
    "\tprint(len(rows.get(\"a\").value_or(ARRAY END)))\n"
    "\tMUTABLE VALUE VARIABLE bags: ARRAY OF Bag = ARRAY END\n"
    "\tbags.push(NEW Bag(items: ARRAY 1, 2, 3 END, x: 7))\n"
    "\tbags.push(NEW Bag(items: ARRAY END, x: 8))\n"
    "\tprint((bags AT 0).x + len((bags AT 0).items))\n"
    "\tMUTABLE VALUE VARIABLE maybes: ARRAY OF (Maybe OF (ARRAY OF integer)) = ARRAY END\n"
    "\tmaybes.push(Some(ARRAY 4, 5 END))\n"
    "\tmaybes.push(None)\n"
    "\tmaybes.push(Some(ARRAY END))\n"
    "\tprint(len(maybes))\n"
    "\tMUTABLE VALUE VARIABLE wraps: ARRAY OF Wrap = ARRAY END\n"
    "\twraps.push(Wrap::Row(ARRAY 9, 10 END))\n"
    "\twraps.push(Wrap::Empty)\n"
    "\tprint(MATCH wraps AT 0 { CASE Wrap::Row(IMMUTABLE VALUE row) THEN len(row), CASE Wrap::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE sets: ARRAY OF (Set OF integer) = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE s: Set OF integer = Set OF integer {}\n"
    "\ts.add(1)\n"
    "\ts.add(2)\n"
    "\tsets.push(s)\n"
    "\tprint(len(sets AT 0))\n"
    "\tMUTABLE VALUE VARIABLE maps: ARRAY OF (Map OF string TO integer) = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 1, \"b\": 2 }\n"
    "\tm.remove(\"a\")\n"
    "\tmaps.push(m)\n"
    "\tprint(len(maps AT 0))\n"
    "\tMUTABLE VALUE VARIABLE tuples: ARRAY OF (ARRAY OF integer, string, ARRAY OF string) = ARRAY END\n"
    "\ttuples.push((ARRAY 1 END, \"t\", ARRAY \"u\" END))\n"
    "\tprint((tuples AT 0).1)\n"
    "\tMUTABLE VALUE VARIABLE kept: ARRAY OF integer = ARRAY 11, 12 END\n"
    "\tMUTABLE VALUE VARIABLE aliased: ARRAY OF (ARRAY OF integer) = ARRAY END\n"
    "\taliased.push(kept)\n"
    "\taliased.push(kept)\n"
    "\tBIND ARRAY END TO aliased\n"
    "\tprint(len(kept))\n"
    "\tprint(kept AT 1)\n"
    "\tMUTABLE VALUE VARIABLE buffered_inner: ARRAY OF integer = ARRAY 21, 22 END\n"
    "\tMUTABLE VALUE VARIABLE buffered: ARRAY OF (ARRAY OF integer) = ARRAY END\n"
    "\tbuffered.push(buffered_inner)\n"
    "\tBIND ARRAY END TO buffered_inner\n"
    "\tprint((buffered AT 0) AT 1)\n"
    "\tBIND ARRAY END TO buffered\n"
    "\tprint(\"buffered dropped\")\n"
    "\tMUTABLE VALUE VARIABLE shared_xs: SHARED ARRAY OF integer = ARRAY 7, 8 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE shared_bags: ARRAY OF SharedBag = ARRAY END\n"
    "\tshared_bags.push(NEW SharedBag(items: shared_xs, x: 1))\n"
    "\tshared_bags.push(NEW SharedBag(items: shared_xs, x: 2))\n"
    "\tMUTABLE VALUE VARIABLE shared_maybes: ARRAY OF (Maybe OF (SHARED ARRAY OF integer)) = ARRAY END\n"
    "\tshared_maybes.push(Some(shared_xs))\n"
    "\tshared_maybes.push(None)\n"
    "\tBIND ARRAY END TO shared_bags\n"
    "\tBIND ARRAY END TO shared_maybes\n"
    "\tprint(len(shared_xs))\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected =
    "64\n"
    "94\n"
    "2\n"
    "2\n"
    "10\n"
    "3\n"
    "2\n"
    "2\n"
    "1\n"
    "t\n"
    "2\n"
    "12\n"
    "22\n"
    "buffered dropped\n"
    "2\n"
    ;

static const char *behavior2_source =
    "PRIVATE STRUCTURE Chain:\n"
    "\tPUBLIC MUTABLE VALUE FIELD next: ARRAY OF Chain\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE Chain\n"
    "\n"
    "PRIVATE GENERATOR FUNCTION tagged(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tDEFER print(\"cleanup \" + name)\n"
    "\tYIELD 1\n"
    "\tYIELD 2\n"
    "END FUNCTION tagged\n"
    "\n"
    "PRIVATE STRUCTURE GenBag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD gen: Iterator OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD tail: ARRAY OF string\n"
    "END STRUCTURE GenBag\n"
    "\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Wrap2\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "\n"
    "PRIVATE STRUCTURE Wrap2:\n"
    "\tPUBLIC MUTABLE VALUE FIELD entries: ARRAY OF (string, Node)\n"
    "END STRUCTURE Wrap2\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = NEW Chain(next: ARRAY END, x: 0)\n"
    "\tBIND 1 TO i\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tBIND NEW Chain(next: ARRAY chain END, x: i) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(chain.x)\n"
    "\tMUTABLE VALUE VARIABLE gen_bags: ARRAY OF GenBag = ARRAY END\n"
    "\tIMMUTABLE VALUE VARIABLE gen_a: Iterator OF integer = tagged(\"a\")\n"
    "\tprint(gen_a.take(1).sum())\n"
    "\tgen_bags.push(NEW GenBag(items: ARRAY 1 END, gen: gen_a, tail: ARRAY \"a\" END))\n"
    "\tIMMUTABLE VALUE VARIABLE gen_b: Iterator OF integer = tagged(\"b\")\n"
    "\tprint(gen_b.take(1).sum())\n"
    "\tgen_bags.push(NEW GenBag(items: ARRAY 2 END, gen: gen_b, tail: ARRAY \"b\" END))\n"
    "\tBIND ARRAY END TO gen_bags\n"
    "\tprint(\"gen dropped\")\n"
    "\tMUTABLE VALUE VARIABLE nodes: Map OF string TO Node = Map OF string TO Node {}\n"
    "\tMUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Wrap2 = ARRAY END AS SHARED ARRAY OF Wrap2\n"
    "\tnodes.insert(\"n\", NEW Node(items: cycle_xs, value: 42))\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: Wrap2 = NEW Wrap2(entries: nodes.entries())\n"
    "\tcycle_xs.push(wrap)\n"
    "\tprint(((cycle_xs AT 0).entries AT 0).1.value)\n"
    "END FUNCTION main\n"
    ;

static const char *behavior2_expected =
    "999\n"
    "1\n"
    "1\n"
    "gen dropped\n"
    "42\n"
    "cleanup b\n"
    "cleanup a\n"
    ;

static void check_bulk_loop(const char *source,
                            const char *expected,
                            size_t bound,
                            const char *shape,
                            size_t baseline) {
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t bulk_before = freya_runtime_bulk_release_items();
        RunResult loop =
            run_source_options(source, jit_enabled, 1);
        size_t bulk =
            freya_runtime_bulk_release_items() - bulk_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, loop.output);
        snprintf(message, sizeof message,
                 "%s teardown released %zu items in bulk",
                 shape, bulk);
        TEST_ASSERT_TRUE_MESSAGE(bulk >= bound, message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}

void test_regression_278_bulk_teardown_nested_container(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source, jit_enabled, 1);
        RunResult behavior2;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        behavior2 = run_source_options(
            behavior2_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior2.status,
                                      behavior2.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior2_expected,
                                 behavior2.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 1000 rounds of a 64-element array of 32-element
       arrays: every outer item and inner scalar releases
       in bulk, 2112 a round. */
    check_bulk_loop(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
        "\tWHILE round LESS THAN 1000:\n"
        "\t\tMUTABLE VALUE VARIABLE outer: ARRAY OF "
        "(ARRAY OF integer) = ARRAY END\n"
        "\t\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\t\tWHILE i LESS THAN 64:\n"
        "\t\t\tMUTABLE VALUE VARIABLE inner: ARRAY OF "
        "integer = ARRAY END\n"
        "\t\t\tMUTABLE VALUE VARIABLE j: integer = 0\n"
        "\t\t\tWHILE j LESS THAN 32:\n"
        "\t\t\t\tinner.push(i + j)\n"
        "\t\t\t\tBIND j + 1 TO j\n"
        "\t\t\tEND\n"
        "\t\t\touter.push(inner)\n"
        "\t\t\tBIND i + 1 TO i\n"
        "\t\tEND\n"
        "\t\tBIND total + len(outer) TO total\n"
        "\t\tBIND round + 1 TO round\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "64000\n", (size_t)2112000, "nested array",
        baseline);

    /* 1000 rounds of a 64-element array of structures
       holding a 32-element bare array: every outer item,
       structure field, nested container, and inner scalar
       releases in bulk, 2240 a round. */
    check_bulk_loop(
        "PRIVATE STRUCTURE Bag:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF "
        "integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Bag\n"
        "\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
        "void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
        "\tWHILE round LESS THAN 1000:\n"
        "\t\tMUTABLE VALUE VARIABLE outer: ARRAY OF Bag "
        "= ARRAY END\n"
        "\t\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\t\tWHILE i LESS THAN 64:\n"
        "\t\t\tMUTABLE VALUE VARIABLE inner: ARRAY OF "
        "integer = ARRAY END\n"
        "\t\t\tMUTABLE VALUE VARIABLE j: integer = 0\n"
        "\t\t\tWHILE j LESS THAN 32:\n"
        "\t\t\t\tinner.push(i + j)\n"
        "\t\t\t\tBIND j + 1 TO j\n"
        "\t\t\tEND\n"
        "\t\t\touter.push(NEW Bag(items: inner, x: i))\n"
        "\t\t\tBIND i + 1 TO i\n"
        "\t\tEND\n"
        "\t\tBIND total + len(outer) TO total\n"
        "\t\tBIND round + 1 TO round\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "64000\n", (size_t)2240000, "structure array",
        baseline);
}
