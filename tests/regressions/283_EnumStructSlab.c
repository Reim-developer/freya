#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: retaining a wide structure allocated a
   private payload slot behind every wider-payload
   enumeration field - the structure payload of the
   Maybe field and the range payload above all - and
   retaining an enumeration over a structure allocated
   a private slot behind the structure fields, although
   the structure field array tail and the structure
   slab can own those slots. The bulk retain now fuses
   both: a structure copy fuses up to sixteen
   wider-payload enumeration fields into its field
   array tail, as fused construction does, and an
   enumeration over a structure retains into one slab
   allocation, fields first and the payload slot in
   the one-slot fused tail the structure records, so
   every structure release pools the whole slab.
   Ownership is the fused tail ownership: releasing
   the structure or the enumeration releases the
   payload and pools the containing allocation once, a
   payload moved out by a pattern or value_or carries
   its storage with it, and materializing copies the
   payload value into a private slot and voids the
   fused slot. A single-word payload still inlines, a
   reference wrapper is still shared through a private
   slot, a wider field past the sixteen cap retains
   into its slab, and a copy past the bulk depth bound
   keeps the worklist private slots.
 *
 * The teeth are the allocation bounds over a wide get
 * loop and a mixed enumeration clone loop: the
 * unfused retain paid one extra allocation per range
 * field and per structure payload. Around them, exact
 * behavior on the VM and the JIT: a wide get mutated
 * apart from the stored row, escaped enumeration
 * fields and a reference alias into one, a payload
 * structure moved out and mutated apart, a popped
 * slab enumeration and a reference alias into a
 * cloned item, seventeen enumeration fields copied
 * and mutated apart, a cycle closing through a slab
 * structure, and a structure chain past the bulk
 * depth bound, all with no heap leak. */

static const char *behavior_source =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tHeld(Inner)\n"
    "\tPair((integer, string))\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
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
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO Row = Map OF integer TO Row {}\n"
    "\trows.insert(7, NEW Row(a: 7, name: \"seven\", items: ARRAY 1, 2 END, wrap: Wrap::Held(NEW Inner(x: 70, label: \"wrap\")), inner: Some(NEW Inner(x: 10, label: \"in\")), span: Wrap::Span(2..5)))\n"
    "\tMUTABLE VALUE VARIABLE got: Row = rows.get(7).value_or(NEW Row(a: 0, name: \"x\", items: ARRAY END, wrap: Wrap::Empty, inner: None, span: Wrap::Empty))\n"
    "\tprint(got.a + len(got.items) + show(got.wrap) + show(got.span))\n"
    "\tprint(MATCH got.inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE escaped: Wrap = got.wrap\n"
    "\tMUTABLE VALUE VARIABLE escaped_inner: Maybe OF Inner = got.inner\n"
    "\tMUTABLE VALUE VARIABLE escaped_span: Wrap = got.span\n"
    "\tBIND Wrap::Nested(Wrap::Held(NEW Inner(x: 5, label: \"nest\"))) TO got.wrap\n"
    "\tBIND None TO got.inner\n"
    "\tBIND Wrap::Span(10..12) TO got.span\n"
    "\tprint(show(escaped))\n"
    "\tprint(MATCH escaped_inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tprint(show(escaped_span))\n"
    "\tprint(show(got.wrap))\n"
    "\tprint(show(got.span))\n"
    "\tprint(show((rows AT 7).wrap))\n"
    "\tprint(MATCH (rows AT 7).inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tprint(show((rows AT 7).span))\n"
    "\tMUTABLE VALUE VARIABLE moved: Inner = escaped_inner.value_or(NEW Inner(x: -1, label: \"none\"))\n"
    "\tBIND 99 TO moved.x\n"
    "\tprint(moved.x)\n"
    "\tprint(MATCH escaped_inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tMUTABLE REFERENCE VARIABLE inner_alias: Maybe OF Inner = got.inner\n"
    "\tBIND Some(NEW Inner(x: 42, label: \"alias\")) TO inner_alias\n"
    "\tprint(MATCH got.inner { CASE Some(IMMUTABLE VALUE v) THEN v.x, CASE None THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF Wrap = ARRAY Wrap::Held(NEW Inner(x: 1, label: \"one\")), Wrap::Span(3..7), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = items\n"
    "\tcopy.push(Wrap::Held(NEW Inner(x: 9, label: \"nine\")))\n"
    "\tMUTABLE VALUE VARIABLE popped: Wrap = copy.pop().value_or(Wrap::Empty)\n"
    "\tprint(show(popped))\n"
    "\tprint(len(items))\n"
    "\tprint(len(copy))\n"
    "\tMUTABLE REFERENCE VARIABLE item_alias: Wrap = copy AT 0\n"
    "\tBIND Wrap::Held(NEW Inner(x: 100, label: \"item\")) TO item_alias\n"
    "\tprint(show(copy AT 0))\n"
    "\tprint(show(items AT 0))\n"
    "\tBIND Wrap::Empty TO copy AT 1\n"
    "\tprint(show(copy AT 1))\n"
    "\tprint(show(items AT 1))\n"
    "\tprint(show(popped))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "82\n"
    "10\n"
    "70\n"
    "10\n"
    "3\n"
    "1005\n"
    "2\n"
    "70\n"
    "10\n"
    "3\n"
    "99\n"
    "10\n"
    "42\n"
    "9\n"
    "3\n"
    "3\n"
    "100\n"
    "1\n"
    "-1\n"
    "4\n"
    "9\n"
    "";

static const char *behavior2_source =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tHeld(Inner)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Link:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD peers: SHARED ARRAY OF Node\n"
    "END STRUCTURE Link\n"
    "\n"
    "PRIVATE ENUMERATION Node:\n"
    "\tHeld(Link)\n"
    "\tEmpty\n"
    "END ENUMERATION Node\n"
    "\n"
    "PRIVATE STRUCTURE ChainNode:\n"
    "\tPUBLIC MUTABLE VALUE FIELD next: Maybe OF ChainNode\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE ChainNode\n"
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
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE cycle: SHARED ARRAY OF Node = ARRAY END AS SHARED ARRAY OF Node\n"
    "\tcycle.push(Node::Held(NEW Link(value: 42, peers: cycle)))\n"
    "\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF Node = ARRAY Node::Empty END\n"
    "\tBIND cycle AT 0 TO snapshot AT 0\n"
    "\tprint(MATCH snapshot AT 0 { CASE Node::Held(IMMUTABLE VALUE link) THEN link.value + len(link.peers), CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE chain: ChainNode = NEW ChainNode(next: None, value: -1)\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 500:\n"
    "\t\tBIND NEW ChainNode(next: Some(chain), value: i) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE chain_copy: ChainNode = chain\n"
    "\tprint(chain_copy.value)\n"
    "\tprint(MATCH chain_copy.next { CASE Some(IMMUTABLE VALUE node) THEN node.value, CASE None THEN -1 })\n"
    "\tBIND 1000 TO chain_copy.value\n"
    "\tprint(chain.value)\n"
    "\tMUTABLE VALUE VARIABLE deep: ARRAY OF ChainNode = ARRAY chain END\n"
    "\tMUTABLE VALUE VARIABLE deep_copy: ARRAY OF ChainNode = deep\n"
    "\tprint((deep_copy AT 0).value)\n"
    "\tMUTABLE VALUE VARIABLE many: Many = NEW Many(f0: Wrap::Held(NEW Inner(x: 0, label: \"x\")), f1: Wrap::Held(NEW Inner(x: 1, label: \"x\")), f2: Wrap::Held(NEW Inner(x: 2, label: \"x\")), f3: Wrap::Held(NEW Inner(x: 3, label: \"x\")), f4: Wrap::Held(NEW Inner(x: 4, label: \"x\")), f5: Wrap::Held(NEW Inner(x: 5, label: \"x\")), f6: Wrap::Held(NEW Inner(x: 6, label: \"x\")), f7: Wrap::Held(NEW Inner(x: 7, label: \"x\")), f8: Wrap::Held(NEW Inner(x: 8, label: \"x\")), f9: Wrap::Held(NEW Inner(x: 9, label: \"x\")), f10: Wrap::Held(NEW Inner(x: 10, label: \"x\")), f11: Wrap::Held(NEW Inner(x: 11, label: \"x\")), f12: Wrap::Held(NEW Inner(x: 12, label: \"x\")), f13: Wrap::Held(NEW Inner(x: 13, label: \"x\")), f14: Wrap::Held(NEW Inner(x: 14, label: \"x\")), f15: Wrap::Held(NEW Inner(x: 15, label: \"x\")), f16: Wrap::Held(NEW Inner(x: 16, label: \"x\")))\n"
    "\tMUTABLE VALUE VARIABLE many_copy: Many = many\n"
    "\tBIND Wrap::Held(NEW Inner(x: 100, label: \"y\")) TO many_copy.f16\n"
    "\tBIND Wrap::Empty TO many_copy.f0\n"
    "\tprint(show(many_copy.f0))\n"
    "\tprint(show(many_copy.f15))\n"
    "\tprint(show(many_copy.f16))\n"
    "\tprint(show(many.f0))\n"
    "\tprint(show(many.f16))\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "43\n"
    "499\n"
    "498\n"
    "499\n"
    "499\n"
    "-1\n"
    "15\n"
    "100\n"
    "0\n"
    "16\n"
    "";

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
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tHeld(Inner)\n"
    "\tPair((integer, integer))\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF Wrap = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 512:\n"
    "\t\tIF i % 3 EQUAL 0:\n"
    "\t\t\titems.push(Wrap::Held(NEW Inner(x: i, label: \"in\", y: i + 1)))\n"
    "\t\tELSE IF i % 3 EQUAL 1:\n"
    "\t\t\titems.push(Wrap::Pair((i, i + 1)))\n"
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

void test_regression_283_enum_struct_slab(void) {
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

    /* 20000 wide gets of a row whose enumeration fields
       carry tuple, structure, and range payloads: each
       get saves the private range slot the unfused
       retain paid behind the row tail. */
    check_allocation_loop(wide_loop_source, "540000\n",
                          (size_t)110000, "wide get", baseline);

    /* 200 copy-on-write clones of a 512-element mixed
       enumeration array: each structure payload item
       saves the private payload slot behind its
       fields. */
    check_allocation_loop(mixed_loop_source, "102600\n",
                          (size_t)85000, "mixed clone", baseline);
}
