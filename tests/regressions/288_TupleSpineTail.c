#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: copying an array of tuples - a clone, a
   share conversion, or the copy-on-write spine behind
   a push, pop, or sort - retained every tuple on its
   own and every range or nested-enumeration field
   behind a private payload slot, and an entries
   snapshot paid the same slot behind every such key
   or value, although the tuple fields share one slab
   allocation whose tail has room for those slots.
   The spine now copies onto one slab - header,
   fields, tail - fusing those fields into the tail
   in field order, the payload retained in the tail
   at the field's own turn. A structure or tuple
   payload field still retains into its own slab, one
   allocation either way. Ownership is the slab
   ownership: the last sibling pools the whole slab,
   tail included, the fused field release never pools
   its slot, a field moved out materializes a private
   slot before it escapes, and a tuple popped out of
   the array keeps the slab alive exactly as long as
   it lives.
 *
 * The teeth are the allocation bounds over a
   copy-on-write push loop and an entries loop: the
   unfused copy paid a tuple slab and a private slot
   per range field and nested enumeration behind
   every tuple, and the unfused snapshot a private
   slot behind every range value. Around them, exact
   behavior on the VM and the JIT: a copy and a
   snapshot mutated apart from their sources, escaped
   enumeration fields and reference aliases into
   both, a tombstoned map snapshot, a snapshot copied
   again, a shared array of tuples, a sorted copy, a
   cycle closing through a snapshot and a copy, a
   chain past the bulk depth bound, and a
   seventeen-field tuple copied whole, all with no
   heap leak. */

static const char *behavior_source =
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
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: ARRAY OF (Wrap, Wrap, Wrap, integer) = ARRAY (Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)), Wrap::Held(NEW Inner(x: 9, label: \"nine\")), 1), (Wrap::Nested(Wrap::Empty), Wrap::Span(0..3), Wrap::Empty, 2) END\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF (Wrap, Wrap, Wrap, integer) = rows\n"
    "\tcopy.push((Wrap::Empty, Wrap::Empty, Wrap::Empty, 3))\n"
    "\tprint(show((copy AT 0).0) + show((copy AT 0).1) + show((copy AT 0).2) + (copy AT 0).3)\n"
    "\tprint(show((copy AT 1).0) + show((copy AT 1).1) + show((copy AT 1).2) + (copy AT 1).3)\n"
    "\tMUTABLE VALUE VARIABLE escaped: Wrap = (copy AT 0).1\n"
    "\tBIND Wrap::Span(0..10) TO (copy AT 0).0\n"
    "\tBIND Wrap::Nested(Wrap::Held(NEW Inner(x: 5, label: \"nest\"))) TO (copy AT 0).1\n"
    "\tprint(show(escaped))\n"
    "\tprint(show((copy AT 0).0))\n"
    "\tprint(show((copy AT 0).1))\n"
    "\tprint(show((rows AT 0).0))\n"
    "\tprint(show((rows AT 0).1))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = (copy AT 1).1\n"
    "\tBIND Wrap::Span(20..27) TO alias\n"
    "\tprint(show((copy AT 1).1))\n"
    "\tprint(show((rows AT 1).1))\n"
    "\tMUTABLE VALUE VARIABLE popped: (Wrap, Wrap, Wrap, integer) = copy.pop().value_or((Wrap::Empty, Wrap::Empty, Wrap::Empty, -1))\n"
    "\tprint(popped.3 + len(copy) + len(rows))\n"
    "\tMUTABLE VALUE VARIABLE first: (Wrap, Wrap, Wrap, integer) = copy AT 0\n"
    "\tBIND Wrap::Span(0..1) TO first.0\n"
    "\tprint(show(first.0))\n"
    "\tprint(show((copy AT 0).0))\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Wrap = Map OF integer TO Wrap {}\n"
    "\ttable.insert(1, Wrap::Span(1..4))\n"
    "\ttable.insert(2, Wrap::Nested(Wrap::Span(2..6)))\n"
    "\ttable.insert(3, Wrap::Held(NEW Inner(x: 7, label: \"seven\")))\n"
    "\ttable.insert(4, Wrap::Span(0..2))\n"
    "\tprint(show(table.remove(2).value_or(Wrap::Empty)))\n"
    "\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF (integer, Wrap) = table.entries()\n"
    "\tprint(len(snapshot))\n"
    "\tprint((snapshot AT 0).0 + show((snapshot AT 0).1))\n"
    "\tprint((snapshot AT 1).0 + show((snapshot AT 1).1))\n"
    "\tprint((snapshot AT 2).0 + show((snapshot AT 2).1))\n"
    "\tMUTABLE VALUE VARIABLE snap_escaped: Wrap = (snapshot AT 0).1\n"
    "\tBIND Wrap::Span(0..9) TO (snapshot AT 0).1\n"
    "\tprint(show(snap_escaped))\n"
    "\tprint(show((snapshot AT 0).1))\n"
    "\tprint(show(table.get(1).value_or(Wrap::Empty)))\n"
    "\tMUTABLE REFERENCE VARIABLE snap_alias: Wrap = (snapshot AT 2).1\n"
    "\tBIND Wrap::Nested(Wrap::Span(0..8)) TO snap_alias\n"
    "\tprint(show((snapshot AT 2).1))\n"
    "\tprint(show(table.get(4).value_or(Wrap::Empty)))\n"
    "\tMUTABLE VALUE VARIABLE snap_copy: ARRAY OF (integer, Wrap) = snapshot\n"
    "\tsnap_copy.push((9, Wrap::Empty))\n"
    "\tBIND Wrap::Span(0..1) TO (snap_copy AT 0).1\n"
    "\tprint(show((snap_copy AT 0).1))\n"
    "\tprint(show((snapshot AT 0).1))\n"
    "\tMUTABLE VALUE VARIABLE snap_popped: (integer, Wrap) = snap_copy.pop().value_or((0, Wrap::Empty))\n"
    "\tprint(snap_popped.0 + len(snap_copy))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF (Wrap, integer) = ARRAY (Wrap::Span(1..4), 1), (Wrap::Nested(Wrap::Span(2..6)), 2) END AS SHARED ARRAY OF (Wrap, integer)\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF (Wrap, integer) = shared\n"
    "\tBIND Wrap::Span(0..10) TO (shared_alias AT 0).0\n"
    "\tprint(show((shared AT 0).0))\n"
    "\tprint(show((shared AT 1).0))\n"
    "\tMUTABLE VALUE VARIABLE sorted: ARRAY OF (Wrap, Wrap, Wrap, integer) = rows.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: (Wrap, Wrap, Wrap, integer), IMMUTABLE VALUE b: (Wrap, Wrap, Wrap, integer)) RETURNS IMMUTABLE VALUE integer THEN b.3 - a.3)\n"
    "\tprint((sorted AT 0).3 + show((sorted AT 0).0))\n"
    "\tprint((sorted AT 1).3 + show((sorted AT 1).0))\n"
    "\tBIND Wrap::Span(0..9) TO (sorted AT 1).0\n"
    "\tprint(show((sorted AT 1).0))\n"
    "\tprint(show((rows AT 1).0))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "1017\n" "1003\n" "1004\n" "10\n" "1005\n" "3\n"
    "1004\n" "7\n" "3\n" "7\n" "1\n" "10\n" "1004\n"
    "3\n" "4\n" "10\n" "6\n" "3\n" "9\n" "3\n"
    "1008\n" "2\n" "1\n" "9\n" "12\n" "10\n"
    "1004\n" "1001\n" "4\n" "9\n" "3\n";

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
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Node = Map OF integer TO Node {}\n"
    "\ttable.insert(7, cycle AT 0)\n"
    "\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF (integer, Node) = table.entries()\n"
    "\tprint(MATCH (snapshot AT 0).1 { CASE Node::Held(IMMUTABLE VALUE t) THEN t.0 + len(t.1) + show(t.2), CASE Node::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE rows: ARRAY OF (Wrap, Node) = ARRAY (Wrap::Span(0..5), cycle AT 0) END\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF (Wrap, Node) = rows\n"
    "\tcopy.push((Wrap::Empty, Node::Empty))\n"
    "\tprint(show((copy AT 0).0))\n"
    "\tBIND Wrap::Span(0..1) TO (copy AT 0).0\n"
    "\tprint(show((copy AT 0).0))\n"
    "\tprint(show((rows AT 0).0))\n"
    "\tMUTABLE VALUE VARIABLE chain: Chain = Chain::Empty\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 500:\n"
    "\t\tBIND Chain::Held((i, Some(chain), Wrap::Span(i..i + 2))) TO chain\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE chain_rows: ARRAY OF (Wrap, Chain) = ARRAY (Wrap::Nested(Wrap::Span(1..4)), chain) END\n"
    "\tMUTABLE VALUE VARIABLE chain_copy: ARRAY OF (Wrap, Chain) = chain_rows\n"
    "\tchain_copy.push((Wrap::Empty, Chain::Empty))\n"
    "\tprint(show((chain_copy AT 0).0) + chain_value((chain_copy AT 0).1))\n"
    "\tprint(MATCH (chain_copy AT 0).1 { CASE Chain::Held(IMMUTABLE VALUE t) THEN MATCH t.1 { CASE Some(IMMUTABLE VALUE next) THEN chain_value(next), CASE None THEN -1 }, CASE Chain::Empty THEN -1 })\n"
    "\tMUTABLE VALUE VARIABLE many: ARRAY OF (Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap) = ARRAY (Wrap::Span(0..2), Wrap::Span(1..3), Wrap::Span(2..4), Wrap::Span(3..5), Wrap::Span(4..6), Wrap::Span(5..7), Wrap::Span(6..8), Wrap::Span(7..9), Wrap::Span(8..10), Wrap::Span(9..11), Wrap::Span(10..12), Wrap::Span(11..13), Wrap::Span(12..14), Wrap::Span(13..15), Wrap::Span(14..16), Wrap::Span(15..17), Wrap::Span(16..18)) END\n"
    "\tMUTABLE VALUE VARIABLE many_copy: ARRAY OF (Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap, Wrap) = many\n"
    "\tmany_copy.push((Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty, Wrap::Empty))\n"
    "\tBIND Wrap::Span(0..10) TO (many_copy AT 0).16\n"
    "\tBIND Wrap::Empty TO (many_copy AT 0).0\n"
    "\tprint(show((many_copy AT 0).0))\n"
    "\tprint(show((many_copy AT 0).15))\n"
    "\tprint(show((many_copy AT 0).16))\n"
    "\tprint(show((many AT 0).0))\n"
    "\tprint(show((many AT 0).16))\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "46\n" "5\n" "1\n" "5\n" "1504\n" "500\n"
    "-1\n" "2\n" "10\n" "2\n" "2\n";

static const char *clone_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN 0 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: ARRAY OF (Wrap, Wrap, integer) = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\trows.push((Wrap::Span(i..i + 3), Wrap::Nested(Wrap::Span(1..4)), i))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 200:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: ARRAY OF (Wrap, Wrap, integer) = rows\n"
    "\t\tcopy.push((Wrap::Empty, Wrap::Empty, i))\n"
    "\t\tBIND total + show((copy AT 0).0) + show((copy AT 999).1) + (copy AT 999).2 + len(copy) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";
static const char *entries_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN 0 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: Map OF integer TO Wrap = Map OF integer TO Wrap {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\trows.insert(i, Wrap::Span(i..i + 3))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 200:\n"
    "\t\tMUTABLE VALUE VARIABLE snapshot: ARRAY OF (integer, Wrap) = rows.entries()\n"
    "\t\tBIND total + show((snapshot AT 0).1) + show((snapshot AT 999).1) + (snapshot AT 999).0 + len(snapshot) TO total\n"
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

void test_regression_288_tuple_spine_tail(void) {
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

    /* 200 copy-on-write pushes over 1000 tuples
       holding a range and a nested range enumeration
       field: each copy is the array and the slab, the
       inner range slot per tuple remaining, saving
       the tuple slab and the private range and nested
       enumeration slots the per-tuple copy paid. */
    check_allocation_loop(clone_loop_source, "601200\n",
                          (size_t)300000, "tuple clone",
                          baseline);

    /* 200 entries snapshots of 1000 range values:
       each snapshot is the array and the slab alone,
       saving the private range slot the unfused spine
       paid behind every entry. */
    check_allocation_loop(entries_loop_source, "401000\n",
                          (size_t)100000, "entries snapshot",
                          baseline);
}
