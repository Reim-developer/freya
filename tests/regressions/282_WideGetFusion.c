#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: retaining a mixed enumeration array - and
   the enumeration field of the wide structure a map get
   returns - allocated a private payload slot behind every
   tuple payload, although the tuple slab header can own
   the slot and the fields in one allocation. The bulk
   retain now fuses the two: an enumeration over a tuple
   retains into a slab of header, payload slot, and tuple
   fields, the tuple naming the header in value_aux as a
   slab tuple does. Ownership is the slab tuple ownership:
   releasing the enumeration releases the payload tuple
   and pools the whole slab, slot included, a payload
   moved out by a pattern or value_or carries the slab
   with it, and materializing the enumeration copies the
   tuple value into a private slot and voids the slab
   slot, leaving the slab to the tuple. A single-word
   payload still inlines with no slot, a reference wrapper
   in a slot is still shared, an enumeration over a
   structure or a range still retains into a private
   slot, and a copy past the bulk depth bound keeps the
   worklist's private slots.
 *
 * The teeth are the allocation bounds over a wide get
 * loop and a mixed clone loop: the unfused retain paid
 * one extra allocation per tuple payload. Around them,
 * exact behavior on the VM and the JIT: a wide get
 * mutated apart from the stored row, an escaped
 * enumeration field and a reference alias into one, a
 * popped slab enumeration and a reference alias into a
 * cloned item, a structure of seventeen enumeration
 * fields copied and mutated apart, a cycle closing
 * through a slab enumeration, and a chain past the bulk
 * depth bound, all with no heap leak. */

static const char *behavior_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tPair((integer, string))\n"
    "\tQuad((integer, integer, integer, integer))\n"
    "\tSpan(range)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE STRUCTURE Row:\n"
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD wrap: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD inner: Maybe OF Inner\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "END STRUCTURE Row\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Quad(IMMUTABLE VALUE q) THEN q.0 + q.3, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO Row = Map OF integer TO Row {}\n"
    "\trows.insert(7, NEW Row(a: 7, name: \"seven\", items: ARRAY 1, 2 END, wrap: Wrap::Pair((7, \"seven\")), inner: Some(NEW Inner(x: 10, label: \"in\")), span: Wrap::Span(2..5)))\n"
    "\tMUTABLE VALUE VARIABLE got: Row = rows.get(7).value_or(NEW Row(a: 0, name: \"x\", items: ARRAY END, wrap: Wrap::Empty, inner: None, span: Wrap::Empty))\n"
    "\tprint(got.a + len(got.items) + show(got.wrap) + show(got.span))\n"
    "\tprint(MATCH got.inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE escaped: Wrap = got.wrap\n"
    "\tBIND Wrap::Quad((1, 2, 3, 4)) TO got.wrap\n"
    "\tBIND None TO got.inner\n"
    "\tprint(show(escaped))\n"
    "\tprint(show(got.wrap))\n"
    "\tprint(show((rows AT 7).wrap))\n"
    "\tprint(MATCH (rows AT 7).inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tMUTABLE REFERENCE VARIABLE wrap_alias: Wrap = got.wrap\n"
    "\tBIND Wrap::Pair((99, \"alias\")) TO wrap_alias\n"
    "\tprint(show(got.wrap))\n"
    "\tprint(show(escaped))\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF Wrap = ARRAY Wrap::Pair((1, \"one\")), Wrap::Quad((2, 3, 4, 5)), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = items\n"
    "\tcopy.push(Wrap::Pair((9, \"nine\")))\n"
    "\tMUTABLE VALUE VARIABLE popped: Wrap = copy.pop().value_or(Wrap::Empty)\n"
    "\tprint(show(popped))\n"
    "\tprint(len(items))\n"
    "\tprint(len(copy))\n"
    "\tMUTABLE REFERENCE VARIABLE item_alias: Wrap = copy AT 0\n"
    "\tBIND Wrap::Pair((100, \"item\")) TO item_alias\n"
    "\tprint(show(copy AT 0))\n"
    "\tprint(show(items AT 0))\n"
    "\tBIND Wrap::Empty TO copy AT 1\n"
    "\tprint(show(copy AT 1))\n"
    "\tprint(show(items AT 1))\n"
    "\tprint(show(popped))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "19\n"
    "10\n"
    "7\n"
    "5\n"
    "7\n"
    "10\n"
    "99\n"
    "7\n"
    "9\n"
    "3\n"
    "3\n"
    "100\n"
    "1\n"
    "-1\n"
    "7\n"
    "9\n";

static const char *behavior2_source =
    "PRIVATE ENUMERATION Node:\n"
    "\tLink((integer, SHARED ARRAY OF Node))\n"
    "\tEmpty\n"
    "END ENUMERATION Node\n"
    "\n"
    "PRIVATE ENUMERATION Chain:\n"
    "\tNest((Chain, integer))\n"
    "\tLeaf\n"
    "END ENUMERATION Chain\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tPair((integer, string))\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Many:\n"
    "\tPUBLIC MUTABLE VALUE FIELD f0: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f1: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f2: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f3: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f4: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f5: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f6: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f7: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f8: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f9: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f10: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f11: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f12: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f13: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f14: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f15: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD f16: Wrap\n"
    "END STRUCTURE Many\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE cycle: SHARED ARRAY OF Node = ARRAY END AS SHARED ARRAY OF Node\n"
    "\tcycle.push(Node::Link((42, cycle)))\n"
    "\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF Node = ARRAY Node::Empty END\n"
    "\tBIND cycle AT 0 TO snapshot AT 0\n"
    "\tprint(MATCH snapshot AT 0 { CASE Node::Link(IMMUTABLE VALUE p) THEN p.0 + len(p.1), CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Leaf\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 500:\n"
    "\t\tBIND Chain::Nest((chain, i)) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE chain_copy: Chain = chain\n"
    "\tprint(MATCH chain_copy { CASE Chain::Nest(IMMUTABLE VALUE nest) THEN nest.1, CASE Chain::Leaf THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE deep: ARRAY OF Chain = ARRAY chain END\n"
    "\tMUTABLE VALUE VARIABLE deep_copy: ARRAY OF Chain = deep\n"
    "\tprint(MATCH deep_copy AT 0 { CASE Chain::Nest(IMMUTABLE VALUE nest) THEN nest.1, CASE Chain::Leaf THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE many: Many = NEW Many(f0: Wrap::Pair((0, \"x\")), f1: Wrap::Pair((1, \"x\")), f2: Wrap::Pair((2, \"x\")), f3: Wrap::Pair((3, \"x\")), f4: Wrap::Pair((4, \"x\")), f5: Wrap::Pair((5, \"x\")), f6: Wrap::Pair((6, \"x\")), f7: Wrap::Pair((7, \"x\")), f8: Wrap::Pair((8, \"x\")), f9: Wrap::Pair((9, \"x\")), f10: Wrap::Pair((10, \"x\")), f11: Wrap::Pair((11, \"x\")), f12: Wrap::Pair((12, \"x\")), f13: Wrap::Pair((13, \"x\")), f14: Wrap::Pair((14, \"x\")), f15: Wrap::Pair((15, \"x\")), f16: Wrap::Pair((16, \"x\")))\n"
    "\tMUTABLE VALUE VARIABLE many_copy: Many = many\n"
    "\tBIND Wrap::Pair((100, \"y\")) TO many_copy.f16\n"
    "\tprint(show(many_copy.f0))\n"
    "\tprint(show(many_copy.f15))\n"
    "\tprint(show(many_copy.f16))\n"
    "\tprint(show(many.f16))\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "43\n"
    "499\n"
    "499\n"
    "0\n"
    "15\n"
    "100\n"
    "16\n";

static const char *wide_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tPair((integer, string))\n"
    "\tSpan(range)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE STRUCTURE Row:\n"
    "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD wrap: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD inner: Maybe OF Inner\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "END STRUCTURE Row\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO Row = Map OF integer TO Row {}\n"
    "\trows.insert(7, NEW Row(a: 7, name: \"seven\", items: ARRAY 1, 2 END, wrap: Wrap::Pair((7, \"seven\")), inner: Some(NEW Inner(x: 10, label: \"in\")), span: Wrap::Span(2..5)))\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE got: Row = rows.get(7).value_or(NEW Row(a: 0, name: \"x\", items: ARRAY END, wrap: Wrap::Empty, inner: None, span: Wrap::Empty))\n"
    "\t\tBIND total + got.a + MATCH got.wrap { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Empty THEN 0 } + MATCH got.inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN 0 } + MATCH got.span { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Empty THEN 0 } TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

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
    "\tWHILE round LESS THAN 200:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = items\n"
    "\t\tcopy.push(Wrap::Empty)\n"
    "\t\tBIND total + len(copy) TO total\n"
    "\t\tBIND round + 1 TO round\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static void check_allocation_loop(const char *source,
                                  const char *expected,
                                  size_t bound,
                                  const char *shape,
                                  size_t baseline) {
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop =
            run_source_options(source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING(expected, loop.output);
        snprintf(message, sizeof message,
                 "%s allocated %zu objects",
                 shape, allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= bound,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}

void test_regression_282_wide_get_fusion(void) {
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

    /* 20000 wide gets of a row whose enumeration field
       carries a tuple payload: each get saves the private
       payload slot the unfused retain paid behind it. */
    check_allocation_loop(wide_loop_source, "540000\n",
                          (size_t)150000, "wide get", baseline);

    /* 200 copy-on-write clones of a 512-element mixed
       enumeration array: each tuple payload item saves
       the private payload slot behind its tuple fields. */
    check_allocation_loop(mixed_loop_source, "102600\n",
                          (size_t)80000, "mixed clone", baseline);
}
