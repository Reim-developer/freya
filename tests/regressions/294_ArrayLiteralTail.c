#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: an array literal built with
   wider-payload enumeration elements paid a private
   payload slot behind every such element, although a
   tuple or structure construction already fuses those
   slots into the tail of its containing allocation.
   BUILD_ARRAY_FUSED fuses at most sixteen element
   payload slots into the tail of the array allocation,
   past the usable capacity: capacity counts usable and
   tail slots together, the array value records the
   tail count under its tag, and growth moves the tail
   past the new usable capacity and repoints every
   fused element at its moved slot. Ownership is the
   fused ownership: a retained copy shares the spine
   and its tail, a copy-on-write spine copy retains
   each element into its own storage and carries no
   tail, and an element moved out by pop or remove, or
   promoted to a reference place, materializes a
   private payload slot before it escapes the items,
   so no tail slot is pooled or moved under a live
   enumeration outside them.
 *
 * The teeth are the allocation bound over an array
   literal loop whose five elements carry three wider
   payloads: each round is the array, the inner
   enumeration slot, and the structure fields, where
   the unfused literal paid a payload slot behind
   every wider element on top of them. Around it,
   exact behavior on the VM and the JIT: growth by
   push and insert past the tail, pop and remove
   escapes read after further growth, a copy mutated
   apart from its source, a reference alias read and
   written after growth, reverse, clear and reuse, a
   shared conversion, nested literal arrays, a
   twenty-element literal past the fused cap, sort,
   equality, membership, iteration, and empty and
   out-of-bounds removal, all with no heap leak. */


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
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)), Wrap::Held(NEW Inner(x: 9, label: \"nine\")), Wrap::Empty END\n"
    "\tprint(show(xs AT 0) + show(xs AT 1) + show(xs AT 2) + show(xs AT 3))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\txs.push(Wrap::Span(i..i + 2))\n"
    "\tEND\n"
    "\tprint(len(xs))\n"
    "\tprint(show(xs AT 0) + show(xs AT 1) + show(xs AT 2) + show(xs AT 43))\n"
    "\txs.insert(0, Wrap::Span(0..10))\n"
    "\tprint(show(xs AT 0) + show(xs AT 1) + show(xs AT 3) + len(xs))\n"
    "\tMUTABLE VALUE VARIABLE popped: Wrap = xs.pop().value_or(Wrap::Empty)\n"
    "\tprint(show(popped) + len(xs))\n"
    "\tMUTABLE VALUE VARIABLE removed: Wrap = xs.remove(1).value_or(Wrap::Empty)\n"
    "\tprint(show(removed) + show(xs AT 0) + show(xs AT 1) + len(xs))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\txs.push(Wrap::Nested(Wrap::Span(0..7)))\n"
    "\tEND\n"
    "\tprint(show(popped) + show(removed) + show(xs AT 2) + len(xs))\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = xs\n"
    "\tcopy.push(Wrap::Span(0..3))\n"
    "\tBIND Wrap::Span(0..12) TO copy AT 0\n"
    "\tprint(show(copy AT 0) + show(xs AT 0) + len(copy) + len(xs))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = xs AT 2\n"
    "\tBIND Wrap::Span(20..27) TO alias\n"
    "\tprint(show(xs AT 2))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\txs.push(Wrap::Empty)\n"
    "\tEND\n"
    "\tprint(show(alias) + show(xs AT 2) + len(xs))\n"
    "\txs.reverse()\n"
    "\tprint(show(xs AT 0) + len(xs))\n"
    "\txs.clear()\n"
    "\tprint(len(xs))\n"
    "\txs.push(Wrap::Span(3..9))\n"
    "\tprint(show(xs AT 0) + len(xs))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF Wrap = ARRAY Wrap::Span(1..5), Wrap::Held(NEW Inner(x: 4, label: \"s\")) END AS SHARED ARRAY OF Wrap\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF Wrap = shared\n"
    "\tshared_alias.push(Wrap::Span(0..2))\n"
    "\tBIND Wrap::Nested(Wrap::Span(0..8)) TO shared_alias AT 0\n"
    "\tprint(show(shared AT 0) + show(shared AT 1) + len(shared))\n"
    "\tMUTABLE VALUE VARIABLE escaped: Wrap = xs AT 0\n"
    "\tBIND Wrap::Span(0..1) TO escaped\n"
    "\tprint(show(escaped) + show(xs AT 0))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "1015\n"
    "44\n"
    "1018\n"
    "67\n"
    "46\n"
    "1060\n"
    "97\n"
    "189\n"
    "7\n"
    "137\n"
    "122\n"
    "0\n"
    "7\n"
    "1015\n"
    "7\n";

static const char *behavior2_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION make_popped() RETURNS IMMUTABLE VALUE Wrap:\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)) END\n"
    "\tRETURN xs.pop().value_or(Wrap::Empty)\n"
    "END FUNCTION make_popped\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(show(make_popped()))\n"
    "\tMUTABLE VALUE VARIABLE nested: ARRAY OF (ARRAY OF Wrap) = ARRAY (ARRAY Wrap::Span(1..4), Wrap::Span(2..9) END), (ARRAY Wrap::Nested(Wrap::Span(0..5)) END) END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..30:\n"
    "\t\tnested.push(ARRAY Wrap::Span(i..i + 1) END)\n"
    "\tEND\n"
    "\tprint(show((nested AT 0) AT 1) + show((nested AT 1) AT 0) + len(nested))\n"
    "\tMUTABLE VALUE VARIABLE inner: ARRAY OF Wrap = nested AT 0\n"
    "\tinner.push(Wrap::Span(0..11))\n"
    "\tprint(show(inner AT 2) + len(nested AT 0))\n"
    "\tMUTABLE VALUE VARIABLE wide: ARRAY OF Wrap = ARRAY Wrap::Span(0..1), Wrap::Span(0..2), Wrap::Span(0..3), Wrap::Span(0..4), Wrap::Span(0..5), Wrap::Span(0..6), Wrap::Span(0..7), Wrap::Span(0..8), Wrap::Span(0..9), Wrap::Span(0..10), Wrap::Span(0..11), Wrap::Span(0..12), Wrap::Span(0..13), Wrap::Span(0..14), Wrap::Span(0..15), Wrap::Span(0..16), Wrap::Span(0..17), Wrap::Span(0..18), Wrap::Span(0..19), Wrap::Span(0..20) END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..30:\n"
    "\t\twide.push(Wrap::Empty)\n"
    "\tEND\n"
    "\tprint(show(wide AT 0) + show(wide AT 15) + show(wide AT 19) + len(wide))\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)), Wrap::Empty END\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = xs AT 1\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..30:\n"
    "\t\txs.push(Wrap::Span(i..i + 2))\n"
    "\tEND\n"
    "\tprint(show(alias))\n"
    "\tBIND Wrap::Span(0..9) TO alias\n"
    "\tprint(show(xs AT 1) + len(xs))\n"
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF Wrap = xs\n"
    "\txs.push(Wrap::Span(0..3))\n"
    "\tcopy.push(Wrap::Span(0..4))\n"
    "\tprint(show(xs AT 0) + show(copy AT 0) + show(copy AT 1) + len(xs) + len(copy))\n"
    "\tMUTABLE VALUE VARIABLE sorted: ARRAY OF Wrap = ARRAY Wrap::Span(0..3), Wrap::Span(0..9), Wrap::Span(0..5) END\n"
    "\tMUTABLE VALUE VARIABLE ordered: ARRAY OF Wrap = sorted.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: Wrap, IMMUTABLE VALUE b: Wrap) RETURNS IMMUTABLE VALUE integer THEN show(b) - show(a))\n"
    "\tprint(show(ordered AT 0) + show(ordered AT 2) + show(sorted AT 0))\n"
    "\tprint(xs EQUAL copy)\n"
    "\tMUTABLE VALUE VARIABLE same: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE same2: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Empty END\n"
    "\tprint(same EQUAL same2)\n"
    "\tprint(Wrap::Span(1..4) IN same)\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE w: Wrap IN same:\n"
    "\t\tBIND total + show(w) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tMUTABLE VALUE VARIABLE empty: ARRAY OF Wrap = ARRAY END\n"
    "\tprint(show(empty.pop().value_or(Wrap::Span(0..6))) + show(empty.remove(0).value_or(Wrap::Span(0..7))))\n"
    "\tprint(show(xs.remove(999).value_or(Wrap::Span(0..8))) + len(xs))\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "1004\n"
    "1044\n"
    "13\n"
    "87\n"
    "1004\n"
    "42\n"
    "83\n"
    "21\n"
    "false\n"
    "true\n"
    "true\n"
    "2\n"
    "13\n"
    "42\n";

static const char *behavior3_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Box:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF Wrap\n"
    "END STRUCTURE Box\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE nested: ARRAY OF (ARRAY OF Wrap) = ARRAY (ARRAY Wrap::Span(1..4), Wrap::Span(2..9) END) END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..30:\n"
    "\t\t(nested AT 0).push(Wrap::Span(i..i + 2))\n"
    "\tEND\n"
    "\tprint(show((nested AT 0) AT 0) + show((nested AT 0) AT 1) + len(nested AT 0))\n"
    "\tMUTABLE VALUE VARIABLE box: Box = NEW Box(items: ARRAY Wrap::Span(1..6), Wrap::Nested(Wrap::Span(0..3)) END)\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..30:\n"
    "\t\tbox.items.push(Wrap::Empty)\n"
    "\tEND\n"
    "\tprint(show(box.items AT 0) + show(box.items AT 1) + len(box.items))\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO (ARRAY OF Wrap) = Map OF integer TO (ARRAY OF Wrap) {}\n"
    "\ttable.insert(7, ARRAY Wrap::Span(2..8), Wrap::Empty END)\n"
    "\tMUTABLE VALUE VARIABLE got: ARRAY OF Wrap = table.get(7).value_or(ARRAY END)\n"
    "\tgot.push(Wrap::Span(0..5))\n"
    "\tprint(show(got AT 0) + len(got) + len(table.get(7).value_or(ARRAY END)))\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Span(2..9) END\n"
    "\tprint(xs.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer THEN show(w)).fold(0, ANONYMOUS FUNCTION (IMMUTABLE VALUE acc: integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN acc + x))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..30:\n"
    "\t\txs.push(Wrap::Nested(Wrap::Span(0..4)))\n"
    "\tEND\n"
    "\tprint(show(xs AT 0) + show(xs AT 1) + len(xs))\n"
    "END FUNCTION main\n";

static const char *behavior3_expected =
    "42\n"
    "1040\n"
    "11\n"
    "10\n"
    "42\n";

static const char *literal_loop_source =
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
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE xs: ARRAY OF Wrap = ARRAY Wrap::Span(0..3), Wrap::Nested(Wrap::Span(1..5)), Wrap::Held(NEW Inner(x: round, label: \"nine\")), Wrap::Span(2..9), Wrap::Empty END\n"
    "\t\tBIND total + len(xs) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

void test_regression_294_array_literal_tail(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        behavior = run_source_options(behavior2_source,
                                      jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior2_expected,
                                 behavior.output);
        behavior = run_source_options(behavior3_source,
                                      jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior3_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 array literals of five elements carrying
       three wider payloads: each round is the array
       with its fused tail, the inner enumeration slot
       behind the nested element, and the structure
       fields behind the held element, where the
       unfused literal paid a private payload slot
       behind every wider element on top of them. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            literal_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("100000\n", loop.output);
        snprintf(message, sizeof message,
                 "array literal allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)80000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
