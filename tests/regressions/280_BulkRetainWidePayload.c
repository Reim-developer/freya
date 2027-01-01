#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: retaining a wide value - the structure a
   map get returns, the enumeration over a tuple an array
   clone spine retains item by item - walked the retain
   worklist, a frame push, an entered turn, a field turn,
   and a completion turn per level, although the copy
   order is a plain depth-first pass: field slots copied
   in bulk, the allocation hook before any field retains,
   fields left to right, an enumeration payload retained
   before the enum value builds. The bulk retain now
   copies that pass inline to a bounded depth, a
   descending field past the bound taking the worklist at
   its turn, so order, allocation points, identity, and
   sharing match the worklist copy child for child: fresh
   storage per level, a fused enum field into a private
   slot, a slab tuple copy owning its fields, a string or
   array-like child shared once per edge, and a reference
   wrapper in a payload slot shared by the copy.
 *
 * The teeth are the bulk bounds over a mixed
   enumeration-array clone loop and a wide map get loop:
   the worklist counted no bulk fields, where the bulk
   pass counts every field and payload it copies inline.
   Around them, exact behavior on the VM and the JIT:
   wide gets hit and missed, a mixed clone mutated apart
   from its source, a holder over an enumeration over a
   structure copied and mutated apart, a thousand-deep
   chain past the bulk depth bound, a slab entries tuple
   mutated apart from the snapshot and the map, a
   generator inside a copied structure whose cleanup
   drains once, and a cycle closing through a map, all
   with no heap leak. */

static const char *behavior_source =
    "PRIVATE STRUCTURE Row:\n"
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "END STRUCTURE Row\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tPair((integer, string))\n"
    "\tQuad((integer, integer, integer, integer))\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD maybe: Maybe OF Row\n"
    "\tPUBLIC MUTABLE VALUE FIELD pair: (integer, string)\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE ENUMERATION Chain:\n"
    "\tNest((Chain, integer))\n"
    "\tLeaf\n"
    "END ENUMERATION Chain\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO Row = Map OF integer TO Row {}\n"
    "\trows.insert(7, NEW Row(a: 7, name: \"seven\", items: ARRAY 1, 2 END))\n"
    "\tprint(rows.get(7).value_or(NEW Row(a: 0, name: \"x\", items: ARRAY END)).a)\n"
    "\tprint(MATCH rows.get(7) { CASE Some(IMMUTABLE VALUE got) THEN got.name, CASE None THEN \"none\" })\n"
    "\tprint(MATCH rows.get(9) { CASE Some(IMMUTABLE VALUE got) THEN got.a, CASE None THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF Wrap = ARRAY Wrap::Pair((1, \"one\")), Wrap::Quad((2, 3, 4, 5)), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = items\n"
    "\tcopy.push(Wrap::Pair((9, \"nine\")))\n"
    "\tBIND Wrap::Empty TO copy AT 0\n"
    "\tprint(len(items))\n"
    "\tprint(len(copy))\n"
    "\tprint(MATCH items AT 0 { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Quad(IMMUTABLE VALUE q) THEN q.0, CASE Wrap::Empty THEN -1 })\n"
    "\tprint(MATCH copy AT 3 { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.1, CASE Wrap::Quad(IMMUTABLE VALUE q) THEN \"quad\", CASE Wrap::Empty THEN \"empty\" })\n"
    "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(maybe: Some(NEW Row(a: 3, name: \"three\", items: ARRAY 8 END)), pair: (4, \"four\"), x: 5)\n"
    "\tMUTABLE VALUE VARIABLE holder_copy: Holder = holder\n"
    "\tBIND 30 TO holder_copy.x\n"
    "\tBIND (40, \"forty\") TO holder_copy.pair\n"
    "\tprint(holder.x)\n"
    "\tprint(holder_copy.x)\n"
    "\tprint(holder.pair.0)\n"
    "\tprint(holder_copy.pair.1)\n"
    "\tprint(MATCH holder.maybe { CASE Some(IMMUTABLE VALUE row) THEN row.a + len(row.items), CASE None THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Leaf\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tBIND Chain::Nest((chain, i)) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE chain_copy: Chain = chain\n"
    "\tprint(MATCH chain_copy { CASE Chain::Nest(IMMUTABLE VALUE nest) THEN nest.1, CASE Chain::Leaf THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Row) = rows.entries()\n"
    "\tMUTABLE VALUE VARIABLE entry: (integer, Row) = entries AT 0\n"
    "\tBIND 70 TO entry.1.a\n"
    "\tprint(entry.1.a)\n"
    "\tprint((entries AT 0).1.a)\n"
    "\tprint((rows AT 7).a)\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "7\n"
    "seven\n"
    "-1\n"
    "3\n"
    "4\n"
    "1\n"
    "nine\n"
    "5\n"
    "30\n"
    "4\n"
    "forty\n"
    "4\n"
    "999\n"
    "70\n"
    "7\n"
    "7\n";

static const char *behavior2_source =
    "PRIVATE GENERATOR FUNCTION tagged(IMMUTABLE VALUE name: string) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tDEFER print(\"cleanup \" + name)\n"
    "\tYIELD 1\n"
    "\tYIELD 2\n"
    "END FUNCTION tagged\n"
    "\n"
    "PRIVATE STRUCTURE GenBag:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD gen: Iterator OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD tail: (string, integer)\n"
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
    "\tIMMUTABLE VALUE VARIABLE gen: Iterator OF integer = tagged(\"g\")\n"
    "\tprint(gen.take(1).sum())\n"
    "\tMUTABLE VALUE VARIABLE bag: GenBag = NEW GenBag(items: ARRAY 1 END, gen: gen, tail: (\"t\", 2))\n"
    "\tMUTABLE VALUE VARIABLE bag_copy: GenBag = bag\n"
    "\tprint(bag_copy.tail.0)\n"
    "\tprint(len(bag_copy.items))\n"
    "\tMUTABLE VALUE VARIABLE nodes: Map OF string TO Node = Map OF string TO Node {}\n"
    "\tMUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Wrap2 = ARRAY END AS SHARED ARRAY OF Wrap2\n"
    "\tnodes.insert(\"n\", NEW Node(items: cycle_xs, value: 42))\n"
    "\tIMMUTABLE VALUE VARIABLE wrap: Wrap2 = NEW Wrap2(entries: nodes.entries())\n"
    "\tcycle_xs.push(wrap)\n"
    "\tMUTABLE VALUE VARIABLE node_copy: Node = nodes AT \"n\"\n"
    "\tprint(node_copy.value)\n"
    "\tprint(((cycle_xs AT 0).entries AT 0).1.value)\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "1\n"
    "t\n"
    "1\n"
    "42\n"
    "42\n"
    "cleanup g\n";

static const char *mixed_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tPair((integer, integer))\n"
    "\tQuad((integer, integer, integer, integer))\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF Wrap = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 512:\n"
    "\t\tIF i % 3 EQUAL 0:\n"
    "\t\t\titems.push(Wrap::Pair((i, i + 1)))\n"
    "\t\tELSE IF i % 3 EQUAL 1:\n"
    "\t\t\titems.push(Wrap::Quad((i, i + 1, i + 2, i + 3)))\n"
    "\t\tELSE:\n"
    "\t\t\titems.push(Wrap::Empty)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE round: integer = 0\n"
    "\tWHILE round LESS THAN 1000:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = items\n"
    "\t\tcopy.push(Wrap::Empty)\n"
    "\t\tBIND total + len(copy) TO total\n"
    "\t\tBIND round + 1 TO round\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *wide_loop_source =
    "PRIVATE STRUCTURE Row:\n"
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD c: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "END STRUCTURE Row\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO Row = Map OF integer TO Row {}\n"
    "\trows.insert(42, NEW Row(a: 42, b: 43, c: 44, name: \"row\"))\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 50000:\n"
    "\t\tMUTABLE VALUE VARIABLE got: Row = rows.get(42).value_or(NEW Row(a: 0, b: 0, c: 0, name: \"x\"))\n"
    "\t\tBIND total + got.a + got.b + got.c TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static void check_bulk_loop(const char *source,
                            const char *expected,
                            size_t bound,
                            const char *shape,
                            size_t baseline) {
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t bulk_before = freya_runtime_bulk_retain_items();
        RunResult loop =
            run_source_options(source, jit_enabled, 1);
        size_t bulk =
            freya_runtime_bulk_retain_items() - bulk_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, loop.output);
        snprintf(message, sizeof message,
                 "%s retain copied %zu items in bulk",
                 shape, bulk);
        TEST_ASSERT_TRUE_MESSAGE(bulk >= bound, message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}

void test_regression_280_bulk_retain_wide_payload(void) {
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

    /* 1000 copy-on-write clones of a 512-element mixed
       enumeration array: each Pair retains a payload and
       two tuple fields in bulk, each Quad a payload and
       four, 1368 a round. */
    check_bulk_loop(mixed_loop_source, "513000\n",
                    (size_t)1300000, "mixed clone", baseline);

    /* 50000 wide map gets: the stored structure retains
       its four fields in bulk on every get. */
    check_bulk_loop(wide_loop_source, "6450000\n",
                    (size_t)200000, "wide get", baseline);
}
