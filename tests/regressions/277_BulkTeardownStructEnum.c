#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: tearing down a map or array of structures,
   or an array of enumerations over structures, walked
   every item through the release worklist - a frame loop
   iteration, a child release, and a container entry per
   item, plus a worklist frame per slotted enumeration -
   although releasing those items only decrements strings
   and pools field and payload storage, with no
   collection, finalizer, or sibling shape change. The
   bulk teardown now releases a bulk-node item inline: a
   structure, tuple, or slotted enumeration of bulk
   leaves, nested to a bounded depth, in exactly the
   frame walk's reverse order with storage pooled after
   its children. The first item that is not a bulk node
   hands the unreleased prefix to the frame walk, which
   checks each remaining child at release time, so a
   mixed container bulks its suffix and array-like
   children keep their cycle-root buffering, collection,
   and finalizer extraction points.
 *
 * The teeth are the bulk item bound over teardown loops
 * on a 64-entry structure map and a 64-element
 * enumeration array: the frame walk released no item of
 * either shape in bulk, where the bulk walk releases
 * every entry and element. Around them, exact behavior
 * on the VM and the JIT: a tombstoned backed map and an
 * inline map of structures, mixed enumeration variants,
 * structures nesting a structure, an enumeration, and a
 * tuple, a structure holding a SHARED array (the
 * non-bulk fallback), a thousand-deep chain past the
 * bulk depth bound, a cycle closing through a map of
 * structures, an inline enumeration over a SHARED array
 * (never bulk: its slot word is the payload itself), and
 * a popped slab tuple outliving its entries snapshot,
 * all with no heap leak. */

static const char *behavior_source =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE ENUMERATION Shape:\n"
    "\tAt(Point)\n"
    "\tEmpty\n"
    "END ENUMERATION Shape\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD point: Point\n"
    "\tPUBLIC MUTABLE VALUE FIELD shape: Shape\n"
    "\tPUBLIC MUTABLE VALUE FIELD pair: (integer, string)\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE STRUCTURE Bag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE Bag\n"
    "\n"
    "PRIVATE STRUCTURE Chain:\n"
    "\tPUBLIC MUTABLE VALUE FIELD next: Maybe OF Chain\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE Chain\n"
    "\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "\n"
    "PRIVATE STRUCTURE Wrap:\n"
    "\tPUBLIC MUTABLE VALUE FIELD entries: ARRAY OF (string, Node)\n"
    "END STRUCTURE Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF integer TO Point = Map OF integer TO Point {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 128:\n"
    "\t\tm.insert(i, NEW Point(x: i, label: \"p\"))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 128:\n"
    "\t\tIF i % 2 EQUAL 0:\n"
    "\t\t\tm.remove(i)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(m))\n"
    "\tprint(m.get(127).value_or(NEW Point(x: -1, label: \"none\")).x)\n"
    "\tMUTABLE VALUE VARIABLE small: Map OF string TO Point = Map OF string TO Point { \"a\": NEW Point(x: 1, label: \"a\") }\n"
    "\tprint(small.get(\"a\").value_or(NEW Point(x: -1, label: \"none\")).label)\n"
    "\tMUTABLE VALUE VARIABLE shapes: ARRAY OF Shape = ARRAY END\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\tIF i % 3 EQUAL 0:\n"
    "\t\t\tshapes.push(Shape::Empty)\n"
    "\t\tEND\n"
    "\t\tIF i % 3 NOT EQUAL 0:\n"
    "\t\t\tshapes.push(Shape::At(NEW Point(x: i, label: \"s\")))\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(shapes))\n"
    "\tprint(MATCH shapes AT 1 { CASE Shape::At(IMMUTABLE VALUE point) THEN point.x, CASE Shape::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE holders: ARRAY OF Holder = ARRAY END\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 32:\n"
    "\t\tholders.push(NEW Holder(point: NEW Point(x: i, label: \"h\"), shape: Shape::At(NEW Point(x: i + 100, label: \"t\")), pair: (i, \"pair\")))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint((holders AT 31).point.x)\n"
    "\tprint((holders AT 31).pair.1)\n"
    "\tMUTABLE VALUE VARIABLE shared_xs: SHARED ARRAY OF integer = ARRAY 7, 8 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE bags: ARRAY OF Bag = ARRAY END\n"
    "\tbags.push(NEW Bag(items: shared_xs, x: 1))\n"
    "\tbags.push(NEW Bag(items: shared_xs, x: 2))\n"
    "\tprint(len(shared_xs))\n"
    "\tprint((bags AT 1).x)\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = NEW Chain(next: None, x: 0)\n"
    "\tBIND 1 TO i\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tBIND NEW Chain(next: Some(chain), x: i) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(chain.x)\n"
    "\tMUTABLE VALUE VARIABLE nodes: Map OF string TO Node = Map OF string TO Node {}\n"
    "\tMUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Wrap = ARRAY END AS SHARED ARRAY OF Wrap\n"
    "\tnodes.insert(\"n\", NEW Node(items: cycle_xs, value: 42))\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: Wrap = NEW Wrap(entries: nodes.entries())\n"
    "\tcycle_xs.push(wrap)\n"
    "\tprint(((cycle_xs AT 0).entries AT 0).1.value)\n"
    "\tMUTABLE VALUE VARIABLE counts: Map OF string TO integer = Map OF string TO integer { \"a\": 1, \"b\": 2, \"c\": 3 }\n"
    "\tMUTABLE VALUE VARIABLE maybe_xs: ARRAY OF (Maybe OF (SHARED ARRAY OF integer)) = ARRAY END\n"
    "\tmaybe_xs.push(Some(shared_xs))\n"
    "\tmaybe_xs.push(None)\n"
    "\tmaybe_xs.push(Some(ARRAY 9 END AS SHARED ARRAY OF integer))\n"
    "\tprint(len(maybe_xs))\n"
    "\tprint(len(shared_xs))\n"
    "\tMUTABLE VALUE VARIABLE popped: ARRAY OF (string, integer) = counts.entries()\n"
    "\tIMMUTABLE VALUE VARIABLE last: (string, integer) = popped.pop().value_or((\"none\", -1))\n"
    "\tprint(last.0)\n"
    "\tprint(len(popped))\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected =
    "64\n"
    "127\n"
    "a\n"
    "64\n"
    "1\n"
    "31\n"
    "pair\n"
    "2\n"
    "2\n"
    "999\n"
    "42\n"
    "3\n"
    "2\n"
    "c\n"
    "2\n";

void test_regression_277_bulk_teardown_struct_enum(void) {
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

    /* The bulk bound: 2000 rounds building and dropping a
       64-entry map of structures release at least the 128
       entry slots of every round in bulk, where the frame
       walk released none of them in bulk. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t bulk_before = freya_runtime_bulk_release_items();
        RunResult map_loop = run_source_options(
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
            "END STRUCTURE Point\n"
            "\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
            "\tWHILE round LESS THAN 2000:\n"
            "\t\tMUTABLE VALUE VARIABLE m: Map OF integer TO "
            "Point = Map OF integer TO Point {}\n"
            "\t\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\t\tWHILE i LESS THAN 64:\n"
            "\t\t\tm.insert(i, NEW Point(x: i, label: "
            "\"p\"))\n"
            "\t\t\tBIND i + 1 TO i\n"
            "\t\tEND\n"
            "\t\tBIND total + len(m) TO total\n"
            "\t\tBIND round + 1 TO round\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t bulk =
            freya_runtime_bulk_release_items() - bulk_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, map_loop.status,
                                      map_loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("128000\n", map_loop.output);
        snprintf(message, sizeof message,
                 "structure map teardown released %zu items "
                 "in bulk",
                 bulk);
        TEST_ASSERT_TRUE_MESSAGE(bulk >= (size_t)256000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The enumeration bound: the same rounds over an array
       of enumerations over structures release at least
       every element in bulk. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t bulk_before = freya_runtime_bulk_release_items();
        RunResult enum_loop = run_source_options(
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
            "END STRUCTURE Point\n"
            "\n"
            "PRIVATE ENUMERATION Shape:\n"
            "\tAt(Point)\n"
            "\tEmpty\n"
            "END ENUMERATION Shape\n"
            "\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
            "\tWHILE round LESS THAN 2000:\n"
            "\t\tMUTABLE VALUE VARIABLE xs: ARRAY OF Shape = "
            "ARRAY END\n"
            "\t\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\t\tWHILE i LESS THAN 64:\n"
            "\t\t\txs.push(Shape::At(NEW Point(x: i, label: "
            "\"p\")))\n"
            "\t\t\tBIND i + 1 TO i\n"
            "\t\tEND\n"
            "\t\tBIND total + len(xs) TO total\n"
            "\t\tBIND round + 1 TO round\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t bulk =
            freya_runtime_bulk_release_items() - bulk_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, enum_loop.status,
                                      enum_loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("128000\n", enum_loop.output);
        snprintf(message, sizeof message,
                 "enumeration array teardown released %zu "
                 "items in bulk",
                 bulk);
        TEST_ASSERT_TRUE_MESSAGE(bulk >= (size_t)128000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
