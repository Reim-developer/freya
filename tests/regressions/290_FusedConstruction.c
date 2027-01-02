#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: constructing a tuple with wider-payload
   enumeration elements, or an enumeration directly
   over a tuple or structure construction, paid the
   field allocation and a private payload slot behind
   every such enumeration, although the retained copy
   of the same value already fuses those slots into
   the slab tail. BUILD_TUPLE_FUSED and
   BUILD_ENUM_FUSED build the slab at construction:
   header, fields, tail for a tuple, the enumeration
   slot leading the tail for a structure payload, a
   wider-payload enumeration element or field of the
   payload construction fusing into the tail past it.
   Ownership is the slab ownership: the tuple or
   payload release pools the whole slab, tail
   included, the fused enumeration release never pools
   its slot, and an enumeration or payload moved out
   materializes a private slot or carries the slab
   exactly as a retained copy does.
 *
 * The teeth are the allocation bounds over a tuple
   construction loop and an enumeration construction
   loop: the unfused tuple paid its field array and a
   slot per range element, and the unfused
   enumerations paid a field allocation and a slot
   each, the tuple payload with a fused element
   paying a third slot. Around them, exact behavior
   on the VM and the JIT: escaped elements and
   payloads mutated apart from their constructions, a
   reference alias into a fused element, a copy
   mutated apart from its source, out-of-order and
   defaulted structure fields, an array of fused
   tuples copied, pushed, and popped, a cycle closing
   through a fused tuple payload, a shared array and
   a sorted copy, a chain past the bulk depth bound,
   and a seventeen-element tuple past the fused cap,
   all with no heap leak. */

static const char *behavior_source =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Maybe OF range = Some(0..2)\n"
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
    "PRIVATE ENUMERATION Node:\n"
    "\tHeld((Wrap, integer))\n"
    "\tEmpty\n"
    "END ENUMERATION Node\n"
    "\n"
    "PRIVATE ENUMERATION Chain:\n"
    "\tHeld((integer, Maybe OF Chain, Wrap))\n"
    "\tEmpty\n"
    "END ENUMERATION Chain\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x + MATCH v.span { CASE Some(IMMUTABLE VALUE r) THEN len(r), CASE None THEN 0 }, CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE row: (Wrap, Wrap, Wrap, integer) = (Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)), Wrap::Held(NEW Inner(label: \"nine\", x: 9, span: Some(0..5))), 1)\n"
    "\tprint(show(row.0) + show(row.1) + show(row.2) + row.3)\n"
    "\tMUTABLE VALUE VARIABLE escaped: Wrap = row.1\n"
    "\tMUTABLE VALUE VARIABLE copy: (Wrap, Wrap, Wrap, integer) = row\n"
    "\tBIND Wrap::Span(0..10) TO copy.0\n"
    "\tBIND Wrap::Nested(Wrap::Held(NEW Inner(x: 5, label: \"nest\"))) TO copy.1\n"
    "\tprint(show(escaped))\n"
    "\tprint(show(copy.0))\n"
    "\tprint(show(copy.1))\n"
    "\tprint(show(row.0))\n"
    "\tprint(show(row.1))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = copy.2\n"
    "\tBIND Wrap::Span(20..27) TO alias\n"
    "\tprint(show(copy.2))\n"
    "\tprint(show(row.2))\n"
    "\tMUTABLE VALUE VARIABLE pair: Wrap = Wrap::Pair((41, \"x\"))\n"
    "\tMUTABLE VALUE VARIABLE payload: (integer, string) = MATCH pair { CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p, CASE _ THEN (0, \"z\") }\n"
    "\tBIND 42 TO payload.0\n"
    "\tprint(payload.0)\n"
    "\tprint(show(pair))\n"
    "\tMUTABLE VALUE VARIABLE held: Wrap = Wrap::Held(NEW Inner(span: Some(3..9), label: \"held\", x: 7))\n"
    "\tMUTABLE VALUE VARIABLE inner: Inner = MATCH held { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v, CASE _ THEN NEW Inner(x: 0, label: \"z\") }\n"
    "\tBIND 8 TO inner.x\n"
    "\tBIND Some(0..1) TO inner.span\n"
    "\tprint(inner.x + MATCH inner.span { CASE Some(IMMUTABLE VALUE r) THEN len(r), CASE None THEN 0 })\n"
    "\tprint(show(held))\n"
    "\tMUTABLE VALUE VARIABLE defaulted: Wrap = Wrap::Held(NEW Inner(x: 3, label: \"d\"))\n"
    "\tprint(show(defaulted))\n"
    "\tMUTABLE VALUE VARIABLE node: Node = Node::Held((Wrap::Span(1..6), 10))\n"
    "\tprint(MATCH node { CASE Node::Held(IMMUTABLE VALUE t) THEN show(t.0) + t.1, CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE node_copy: Node = node\n"
    "\tprint(MATCH node_copy { CASE Node::Held(IMMUTABLE VALUE t) THEN show(t.0) + t.1, CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE rows: ARRAY OF (Wrap, integer) = ARRAY (Wrap::Span(1..4), 1), (Wrap::Nested(Wrap::Span(2..6)), 2) END\n"
    "\tMUTABLE VALUE VARIABLE rows_copy: ARRAY OF (Wrap, integer) = rows\n"
    "\trows_copy.push((Wrap::Empty, 3))\n"
    "\tBIND Wrap::Span(0..9) TO (rows_copy AT 0).0\n"
    "\tprint(show((rows_copy AT 0).0) + show((rows AT 0).0) + len(rows_copy))\n"
    "\tMUTABLE VALUE VARIABLE popped: (Wrap, integer) = rows_copy.pop().value_or((Wrap::Empty, -1))\n"
    "\tprint(popped.1 + show(popped.0))\n"
    "END FUNCTION main\n"
;

static const char *behavior_expected =
    "1022\n" "1004\n" "10\n" "1007\n" "3\n" "1004\n"
    "7\n" "14\n" "42\n" "41\n" "9\n" "13\n" "5\n"
    "15\n" "15\n" "15\n" "2\n";

static const char *behavior2_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE ENUMERATION Node:\n"
    "\tHeld((integer, SHARED ARRAY OF Node, Wrap))\n"
    "\tEmpty\n"
    "END ENUMERATION Node\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE cycle: SHARED ARRAY OF Node = ARRAY END AS SHARED ARRAY OF Node\n"
    "\tcycle.push(Node::Held((42, cycle, Wrap::Span(1..4))))\n"
    "\tprint(MATCH (cycle AT 0) { CASE Node::Held(IMMUTABLE VALUE t) THEN t.0 + len(t.1) + show(t.2), CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Node = Map OF integer TO Node {}\n"
    "\ttable.insert(7, cycle AT 0)\n"
    "\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF (integer, Node) = table.entries()\n"
    "\tprint(MATCH (snapshot AT 0).1 { CASE Node::Held(IMMUTABLE VALUE t) THEN t.0 + len(t.1) + show(t.2), CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF (Wrap, integer) = ARRAY (Wrap::Span(1..4), 1), (Wrap::Nested(Wrap::Span(2..6)), 2) END AS SHARED ARRAY OF (Wrap, integer)\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF (Wrap, integer) = shared\n"
    "\tBIND Wrap::Span(0..10) TO (shared_alias AT 0).0\n"
    "\tprint(show((shared AT 0).0))\n"
    "\tprint(show((shared AT 1).0))\n"
    "\tMUTABLE VALUE VARIABLE sorted: ARRAY OF (Wrap, integer) = ARRAY (Wrap::Span(1..4), 1), (Wrap::Span(0..3), 2) END\n"
    "\tMUTABLE VALUE VARIABLE ordered: ARRAY OF (Wrap, integer) = sorted.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: (Wrap, integer), IMMUTABLE VALUE b: (Wrap, integer)) RETURNS IMMUTABLE VALUE integer THEN b.1 - a.1)\n"
    "\tprint((ordered AT 0).1 + show((ordered AT 0).0))\n"
    "\tprint((ordered AT 1).1 + show((ordered AT 1).0))\n"
    "END FUNCTION main\n"
;

static const char *behavior2_expected =
    "46\n" "46\n" "10\n" "1004\n" "5\n" "4\n";

static const char *behavior3_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE ENUMERATION Chain:\n"
    "\tHeld((integer, Maybe OF Chain, Wrap))\n"
    "\tEmpty\n"
    "END ENUMERATION Chain\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Empty\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 500:\n"
    "\t\tBIND Chain::Held((i, Some(chain), Wrap::Span(i..i + 2))) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE chain_copy: Chain = chain\n"
    "\tprint(MATCH chain_copy { CASE Chain::Held(IMMUTABLE VALUE t) THEN t.0 + show(t.2), CASE Chain::Empty THEN -1 })\n"
    "\tprint(MATCH chain_copy { CASE Chain::Held(IMMUTABLE VALUE t) THEN MATCH t.1 { CASE Some(IMMUTABLE VALUE next) THEN MATCH next { CASE Chain::Held(IMMUTABLE VALUE u) THEN u.0 + show(u.2), CASE Chain::Empty THEN -1 }, CASE None THEN -1 }, CASE Chain::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE many: (Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap) = (Wrap::Span(0..2), Wrap::Span(1..3), Wrap::Span(2..4), Wrap::Span(3..5), Wrap::Span(4..6), Wrap::Span(5..7), Wrap::Span(6..8), Wrap::Span(7..9), Wrap::Span(8..10), Wrap::Span(9..11), Wrap::Span(10..12), Wrap::Span(11..13), Wrap::Span(12..14), Wrap::Span(13..15), Wrap::Span(14..16), Wrap::Span(15..17), Wrap::Span(16..18))\n"
    "\tMUTABLE VALUE VARIABLE many_copy: (Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap) = many\n"
    "\tBIND Wrap::Span(0..10) TO many_copy.16\n"
    "\tBIND Wrap::Empty TO many_copy.0\n"
    "\tprint(show(many_copy.0))\n"
    "\tprint(show(many_copy.15))\n"
    "\tprint(show(many_copy.16))\n"
    "\tprint(show(many.0))\n"
    "\tprint(show(many.16))\n"
    "END FUNCTION main\n"
;

static const char *behavior3_expected =
    "501\n" "500\n" "-1\n" "2\n" "10\n" "2\n" "2\n";

static const char *tuple_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE row: (Wrap, Wrap, integer) = (Wrap::Span(i..i + 3), Wrap::Span(i..i + 2), i)\n"
    "\t\tBIND total + MATCH row.0 { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Empty THEN 0 } + MATCH row.1 { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Empty THEN 0 } + row.2 TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *enum_loop_source =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Maybe OF range\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tHeld(Inner)\n"
    "\tPair((integer, string))\n"
    "\tSpan(range)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE ENUMERATION Node:\n"
    "\tHeld((Wrap, integer))\n"
    "\tEmpty\n"
    "END ENUMERATION Node\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE a: Wrap = Wrap::Pair((i, \"x\"))\n"
    "\t\tMUTABLE VALUE VARIABLE b: Wrap = Wrap::Held(NEW Inner(x: i, span: None, label: \"y\"))\n"
    "\t\tMUTABLE VALUE VARIABLE c: Node = Node::Held((Wrap::Span(i..i + 3), i))\n"
    "\t\tMUTABLE VALUE VARIABLE d: Wrap = Wrap::Held(NEW Inner(x: i, span: Some(i..i + 2), label: \"z\"))\n"
    "\t\tBIND total + MATCH a { CASE Wrap::Pair(_) THEN 1, CASE _ THEN 0 } + MATCH b { CASE Wrap::Held(_) THEN 2, CASE _ THEN 0 } + MATCH c { CASE Node::Held(_) THEN 4, CASE Node::Empty THEN 0 } + MATCH d { CASE Wrap::Held(_) THEN 8, CASE _ THEN 0 } TO total\n"
    "\t\tBIND i + 1 TO i\n"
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

void test_regression_290_fused_construction(void) {
    const char *const sources[] = {
        behavior_source, behavior2_source, behavior3_source};
    const char *const expected[] = {
        behavior_expected, behavior2_expected,
        behavior3_expected};
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    size_t i;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        for (i = 0; i < sizeof sources / sizeof sources[0];
             i++) {
            RunResult behavior = run_source_options(
                sources[i], jit_enabled, 1);
            TEST_ASSERT_EQUAL_INT_MESSAGE(
                0, behavior.status, behavior.diagnostics);
            TEST_ASSERT_EQUAL_STRING(expected[i],
                                     behavior.output);
        }
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 tuples holding two range enumerations:
       each construction is the slab alone, saving the
       private range slot the unfused construction paid
       behind every element. */
    check_allocation_loop(tuple_loop_source, "200090000\n",
                          (size_t)30000, "tuple construction",
                          baseline);

    /* 20000 rounds of four enumerations over a tuple
       construction, a structure construction, a tuple
       construction holding a range enumeration, and a
       structure construction holding a fused field:
       each construction is its slab alone, saving the
       payload slot the unfused construction paid
       behind every field allocation. */
    check_allocation_loop(enum_loop_source, "300000\n",
                          (size_t)120000,
                          "enumeration construction",
                          baseline);
}
