#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: retaining a tuple allocated a private
   payload slot behind every range or nested-enumeration
   field, and retaining an enumeration over a tuple paid
   the same slot behind the slab fields, although those
   payloads have no field allocation of their own for a
   slab to absorb the slot into. The bulk retain now
   fuses up to sixteen such fields into the tail of the
   tuple slab allocation - header, fields, tail - and
   into the tail of the enumeration tuple slab past its
   fields. A structure or tuple payload field still
   retains into its own slab, one allocation either
   way, and its fused marker never names a tail field:
   the tail slot pointer does. Ownership is the slab
   ownership: releasing the tuple pools the whole slab,
   tail included, the fused field release never pools
   its slot, a field moved out materializes a private
   slot before it escapes, and a payload moved out of
   the enumeration carries the slab with it.
 *
 * The teeth are the allocation bounds over a tuple
 * copy loop and a map get loop: the unfused retain
 * paid one extra allocation per range field and per
 * nested enumeration. Around them, exact behavior on
 * the VM and the JIT: a map get tuple mutated apart
 * from the stored row, escaped enumeration fields and
 * a reference alias into one, a tuple moved out of an
 * option and mutated apart, a popped tuple and a
 * reference alias into a cloned item, seventeen
 * range fields copied and mutated apart, a cycle
 * closing through a slab tuple, and a chain past the
 * bulk depth bound, all with no heap leak. */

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
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Pair(IMMUTABLE VALUE p) THEN p.0, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO (Wrap, Wrap, Wrap, integer) = Map OF integer TO (Wrap, Wrap, Wrap, integer) {}\n"
    "\trows.insert(7, (Wrap::Held(NEW Inner(x: 70, label: \"wrap\")), Wrap::Span(2..5), Wrap::Nested(Wrap::Span(1..4)), 7))\n"
    "\tMUTABLE VALUE VARIABLE got: (Wrap, Wrap, Wrap, integer) = rows.get(7).value_or((Wrap::Empty, Wrap::Empty, Wrap::Empty, 0))\n"
    "\tprint(show(got.0) + show(got.1) + show(got.2) + got.3)\n"
    "\tMUTABLE VALUE VARIABLE escaped_span: Wrap = got.1\n"
    "\tMUTABLE VALUE VARIABLE escaped_nested: Wrap = got.2\n"
    "\tMUTABLE VALUE VARIABLE escaped_held: Wrap = got.0\n"
    "\tBIND Wrap::Span(10..12) TO got.1\n"
    "\tBIND Wrap::Nested(Wrap::Held(NEW Inner(x: 5, label: \"nest\"))) TO got.2\n"
    "\tBIND Wrap::Empty TO got.0\n"
    "\tprint(show(escaped_span))\n"
    "\tprint(show(escaped_nested))\n"
    "\tprint(show(escaped_held))\n"
    "\tprint(show(got.1))\n"
    "\tprint(show(got.2))\n"
    "\tprint(show((rows AT 7).0))\n"
    "\tprint(show((rows AT 7).1))\n"
    "\tprint(show((rows AT 7).2))\n"
    "\tMUTABLE REFERENCE VARIABLE span_alias: Wrap = got.1\n"
    "\tBIND Wrap::Span(20..27) TO span_alias\n"
    "\tprint(show(got.1))\n"
    "\tprint(show(escaped_span))\n"
    "\tMUTABLE VALUE VARIABLE maybe_row: Maybe OF (Wrap, Wrap) = Some((Wrap::Span(3..9), Wrap::Nested(Wrap::Span(0..2))))\n"
    "\tMUTABLE VALUE VARIABLE moved: (Wrap, Wrap) = maybe_row.value_or((Wrap::Empty, Wrap::Empty))\n"
    "\tBIND Wrap::Span(0..1) TO moved.0\n"
    "\tprint(show(moved.0))\n"
    "\tprint(show(moved.1))\n"
    "\tprint(MATCH maybe_row { CASE Some(IMMUTABLE VALUE pair) THEN show(pair.0) + show(pair.1), CASE None THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE items: ARRAY OF (Wrap, Wrap, integer) = ARRAY (Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)), 1), (Wrap::Held(NEW Inner(x: 9, label: \"nine\")), Wrap::Span(0..3), 2) END\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF (Wrap, Wrap, integer) = items\n"
    "\tcopy.push((Wrap::Empty, Wrap::Empty, 3))\n"
    "\tMUTABLE VALUE VARIABLE popped: (Wrap, Wrap, integer) = copy.pop().value_or((Wrap::Empty, Wrap::Empty, -1))\n"
    "\tprint(show(popped.0) + popped.2)\n"
    "\tMUTABLE VALUE VARIABLE first: (Wrap, Wrap, integer) = copy AT 0\n"
    "\tBIND Wrap::Span(0..10) TO first.0\n"
    "\tprint(show(first.0))\n"
    "\tprint(show((copy AT 0).0))\n"
    "\tprint(show((items AT 0).0))\n"
    "\tprint(show((items AT 1).0))\n"
    "\tprint(len(items))\n"
    "\tprint(len(copy))\n"
    "\tMUTABLE REFERENCE VARIABLE item_alias: Wrap = (copy AT 0).1\n"
    "\tBIND Wrap::Nested(Wrap::Span(0..8)) TO item_alias\n"
    "\tprint(show((copy AT 0).1))\n"
    "\tprint(show((items AT 0).1))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "1083\n"
    "3\n"
    "1003\n"
    "70\n"
    "2\n"
    "1005\n"
    "70\n"
    "3\n"
    "1003\n"
    "7\n"
    "3\n"
    "1\n"
    "1002\n"
    "1008\n"
    "2\n"
    "10\n"
    "3\n"
    "3\n"
    "9\n"
    "2\n"
    "2\n"
    "1008\n"
    "1004\n"
    "";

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
    "PRIVATE ENUMERATION Chain:\n"
    "\tHeld((integer, Maybe OF Chain, Wrap))\n"
    "\tEmpty\n"
    "END ENUMERATION Chain\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION chain_value(IMMUTABLE VALUE c: Chain) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH c { CASE Chain::Held(IMMUTABLE VALUE t) THEN t.0 + show(t.2), CASE Chain::Empty THEN -1 }\n"
    "END FUNCTION chain_value\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE cycle: SHARED ARRAY OF Node = ARRAY END AS SHARED ARRAY OF Node\n"
    "\tcycle.push(Node::Held((42, cycle, Wrap::Span(1..4))))\n"
    "\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF Node = ARRAY Node::Empty END\n"
    "\tBIND cycle AT 0 TO snapshot AT 0\n"
    "\tprint(MATCH snapshot AT 0 { CASE Node::Held(IMMUTABLE VALUE t) THEN t.0 + len(t.1) + show(t.2), CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Empty\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 500:\n"
    "\t\tBIND Chain::Held((i, Some(chain), Wrap::Span(i..i + 2))) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE chain_copy: Chain = chain\n"
    "\tprint(chain_value(chain_copy))\n"
    "\tprint(MATCH chain_copy { CASE Chain::Held(IMMUTABLE VALUE t) THEN MATCH t.1 { CASE Some(IMMUTABLE VALUE next) THEN chain_value(next), CASE None THEN -1 }, CASE Chain::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE many: (Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap) = (Wrap::Span(0..2), Wrap::Span(1..3), Wrap::Span(2..4), Wrap::Span(3..5), Wrap::Span(4..6), Wrap::Span(5..7), Wrap::Span(6..8), Wrap::Span(7..9), Wrap::Span(8..10), Wrap::Span(9..11), Wrap::Span(10..12), Wrap::Span(11..13), Wrap::Span(12..14), Wrap::Span(13..15), Wrap::Span(14..16), Wrap::Span(15..17), Wrap::Span(16..18))\n"
    "\tMUTABLE VALUE VARIABLE many_copy: (Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap) = many\n"
    "\tBIND Wrap::Span(0..10) TO many_copy.16\n"
    "\tBIND Wrap::Empty TO many_copy.0\n"
    "\tprint(show(many_copy.0))\n"
    "\tprint(show(many_copy.15))\n"
    "\tprint(show(many_copy.16))\n"
    "\tprint(show(many.0))\n"
    "\tprint(show(many.16))\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "46\n"
    "501\n"
    "500\n"
    "-1\n"
    "2\n"
    "10\n"
    "2\n"
    "2\n"
    "";

static const char *tuple_loop_source =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tHeld(Inner)\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN 0 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE row: (Wrap, Wrap, Wrap, integer) = (Wrap::Held(NEW Inner(x: 7, label: \"in\")), Wrap::Span(2..5), Wrap::Nested(Wrap::Span(1..4)), 7)\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: (Wrap, Wrap, Wrap, integer) = row\n"
    "\t\tBIND total + show(copy.0) + show(copy.1) + show(copy.2) + copy.3 TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *get_loop_source =
    "PRIVATE STRUCTURE Inner:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Inner\n"
    "\n"
    "PRIVATE ENUMERATION Wrap:\n"
    "\tHeld(Inner)\n"
    "\tSpan(range)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Empty THEN 0 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO (Wrap, Wrap, integer, string) = Map OF integer TO (Wrap, Wrap, integer, string) {}\n"
    "\trows.insert(7, (Wrap::Held(NEW Inner(x: 70, label: \"wrap\")), Wrap::Span(2..5), 7, \"seven\"))\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 20000:\n"
    "\t\tMUTABLE VALUE VARIABLE got: (Wrap, Wrap, integer, string) = rows.get(7).value_or((Wrap::Empty, Wrap::Empty, 0, \"x\"))\n"
    "\t\tBIND total + show(got.0) + show(got.1) + got.2 TO total\n"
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

void test_regression_285_tuple_enum_tail(void) {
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

    /* 20000 copies of a tuple holding a structure, a
       range, and a nested range enumeration field:
       each copy saves the private range slot and the
       private nested enumeration slot the unfused
       retain paid behind the tuple fields. */
    check_allocation_loop(tuple_loop_source, "20400000\n",
                          (size_t)150000, "tuple copy",
                          baseline);

    /* 20000 map gets of a tuple holding a structure
       and a range enumeration field: each get saves
       the private range slot the unfused retain paid
       behind the enumeration tuple slab fields. */
    check_allocation_loop(get_loop_source, "1600000\n",
                          (size_t)110000, "tuple get",
                          baseline);
}
