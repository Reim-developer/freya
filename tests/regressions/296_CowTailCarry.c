#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a copy-on-write spine copy of an array
   literal with a fused payload tail retained every
   enumeration element into its own storage and
   carried no tail, although the literal already held
   those payload slots in the tail of its allocation,
   and a keys, values, or elements snapshot retained
   every enumeration slot behind a private payload
   slot the same way. The spine copy and the snapshot
   now carry a fused tail into the fresh allocation:
   at most sixteen range or nested-enumeration
   elements in destination order fuse their payload
   slots into the tail past the usable capacity,
   whether the source held them fused or behind
   private slots, and every other element retains
   into its own storage. The tail is new storage,
   never the source tail, so growth of the copy moves
   its tail alone, a place write through the copy
   lands in the copy alone, and an element moved out
   or promoted to a reference place materializes a
   private slot before it escapes, exactly as a
   literal tail element does.
 *
 * The teeth are the allocation bounds over a
   copy-on-write push and reverse loop over a
   sixteen-element literal tail array, where each
   copy is the one array allocation and the unfused
   copy paid a private payload slot behind every
   element on top of it, and over a values snapshot
   loop over sixteen range-enumeration values on the
   same terms. Around them, exact behavior on the VM
   and the JIT: push, insert at both ends, remove,
   reverse, and pop escapes read after further
   growth, a reference alias written after growth, a
   clone and a shared conversion mutated apart from
   their source, a values snapshot mutated apart
   from its map, a twenty-four-element array past
   the fused cap reversed and grown, sort, iteration
   over a clone, and an empty array copied, cleared,
   and reused, all with no heap leak. */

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
    "\tMUTABLE VALUE VARIABLE base: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Nested(Wrap::Span(2..6)), Wrap::Held(NEW Inner(x: 9, label: \"nine\")), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE pushed: ARRAY OF Wrap = base\n"
    "\tpushed.push(Wrap::Span(0..5))\n"
    "\tBIND Wrap::Span(0..12) TO pushed AT 0\n"
    "\tprint(show(pushed AT 0) + show(pushed AT 1) + show(base AT 0) + len(pushed) + len(base))\n"
    "\tMUTABLE VALUE VARIABLE inserted: ARRAY OF Wrap = base\n"
    "\tinserted.insert(0, Wrap::Span(0..10))\n"
    "\tinserted.insert(5, Wrap::Span(0..7))\n"
    "\tprint(show(inserted AT 0) + show(inserted AT 1) + show(inserted AT 5) + len(inserted))\n"
    "\tMUTABLE VALUE VARIABLE removed_copy: ARRAY OF Wrap = base\n"
    "\tMUTABLE VALUE VARIABLE removed: Wrap = removed_copy.remove(1).value_or(Wrap::Empty)\n"
    "\tprint(show(removed) + show(removed_copy AT 0) + show(removed_copy AT 1) + len(removed_copy) + len(base))\n"
    "\tMUTABLE VALUE VARIABLE reversed: ARRAY OF Wrap = base\n"
    "\treversed.reverse()\n"
    "\tprint(show(reversed AT 0) + show(reversed AT 2) + show(reversed AT 3) + show(base AT 0))\n"
    "\tMUTABLE VALUE VARIABLE popped_copy: ARRAY OF Wrap = pushed\n"
    "\tMUTABLE VALUE VARIABLE popped: Wrap = popped_copy.pop().value_or(Wrap::Empty)\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpopped_copy.push(Wrap::Nested(Wrap::Span(0..7)))\n"
    "\tEND\n"
    "\tprint(show(popped) + show(popped_copy AT 0) + len(popped_copy))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = pushed AT 1\n"
    "\tBIND Wrap::Span(20..27) TO alias\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpushed.push(Wrap::Empty)\n"
    "\tEND\n"
    "\tprint(show(alias) + show(pushed AT 1) + show(base AT 1) + len(pushed))\n"
    "\tMUTABLE VALUE VARIABLE cloned: ARRAY OF Wrap = base.clone()\n"
    "\tcloned.push(Wrap::Span(0..3))\n"
    "\tprint(show(cloned AT 0) + len(cloned) + len(base))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF Wrap = base AS SHARED ARRAY OF Wrap\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF Wrap = shared\n"
    "\tshared_alias.push(Wrap::Span(0..2))\n"
    "\tBIND Wrap::Nested(Wrap::Span(0..8)) TO shared_alias AT 0\n"
    "\tprint(show(shared AT 0) + show(shared AT 1) + len(shared) + show(base AT 0))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "1028\n"
    "26\n"
    "1023\n"
    "1009\n"
    "61\n"
    "1063\n"
    "12\n"
    "2020\n";

static const char *behavior2_source =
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
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Wrap = Map OF integer TO Wrap {}\n"
    "\ttable.insert(1, Wrap::Span(1..4))\n"
    "\ttable.insert(2, Wrap::Nested(Wrap::Span(2..6)))\n"
    "\ttable.insert(3, Wrap::Held(NEW Inner(x: 4, label: \"s\")))\n"
    "\tMUTABLE VALUE VARIABLE values: ARRAY OF Wrap = table.values()\n"
    "\tvalues.push(Wrap::Span(0..6))\n"
    "\tBIND Wrap::Span(0..11) TO values AT 0\n"
    "\tprint(show(values AT 0) + show(values AT 1) + show(table.get(1).value_or(Wrap::Empty)) + len(values))\n"
    "\tMUTABLE VALUE VARIABLE wide: ARRAY OF Wrap = ARRAY END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..24:\n"
    "\t\twide.push(Wrap::Span(i..i + 2))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE wide_copy: ARRAY OF Wrap = wide\n"
    "\twide_copy.reverse()\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\twide_copy.push(Wrap::Span(0..9))\n"
    "\tEND\n"
    "\tprint(show(wide_copy AT 0) + show(wide_copy AT 23) + len(wide_copy) + len(wide))\n"
    "\tMUTABLE VALUE VARIABLE sorted: ARRAY OF Wrap = ARRAY Wrap::Span(0..3), Wrap::Span(0..9), Wrap::Span(0..5) END\n"
    "\tMUTABLE VALUE VARIABLE ordered: ARRAY OF Wrap = sorted.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: Wrap, IMMUTABLE VALUE b: Wrap) RETURNS IMMUTABLE VALUE integer THEN show(b) - show(a))\n"
    "\tprint(show(ordered AT 0) + show(ordered AT 2) + show(sorted AT 0))\n"
    "\tMUTABLE VALUE VARIABLE same: ARRAY OF Wrap = ARRAY Wrap::Span(1..4), Wrap::Empty END\n"
    "\tMUTABLE VALUE VARIABLE iter_total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE w: Wrap IN same.clone():\n"
    "\t\tBIND iter_total + show(w) TO iter_total\n"
    "\tEND\n"
    "\tprint(iter_total)\n"
    "\tMUTABLE VALUE VARIABLE empty: ARRAY OF Wrap = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE empty_copy: ARRAY OF Wrap = empty\n"
    "\tempty_copy.push(Wrap::Span(3..9))\n"
    "\tprint(show(empty_copy AT 0) + len(empty) + len(empty_copy))\n"
    "\tempty_copy.clear()\n"
    "\tempty_copy.push(Wrap::Nested(Wrap::Span(0..4)))\n"
    "\tprint(show(empty_copy AT 0) + len(empty_copy))\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "1022\n"
    "92\n"
    "21\n"
    "2\n"
    "7\n"
    "1005\n";

static const char *cow_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE base: ARRAY OF Wrap = ARRAY Wrap::Span(0..3), Wrap::Span(1..4), Wrap::Span(2..5), Wrap::Span(3..6), Wrap::Span(4..7), Wrap::Span(5..8), Wrap::Span(6..9), Wrap::Span(7..10), Wrap::Span(8..11), Wrap::Span(9..12), Wrap::Span(10..13), Wrap::Span(11..14), Wrap::Span(12..15), Wrap::Span(13..16), Wrap::Span(14..17), Wrap::Span(15..18) END\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE alias: ARRAY OF Wrap = base\n"
    "\t\talias.push(Wrap::Empty)\n"
    "\t\tBIND total + len(alias) TO total\n"
    "\t\tMUTABLE VALUE VARIABLE alias2: ARRAY OF Wrap = base\n"
    "\t\talias2.reverse()\n"
    "\t\tBIND total + len(alias2) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(len(base))\n"
    "END FUNCTION main\n";

static const char *values_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Wrap = Map OF integer TO Wrap {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\ttable.insert(i, Wrap::Span(i..i + 3))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE values: ARRAY OF Wrap = table.values()\n"
    "\t\tBIND total + len(values) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

void test_regression_296_cow_tail_carry(void) {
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
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 copy-on-write push and reverse copies of
       a sixteen-element literal tail array: each copy
       is the array with its carried tail, where the
       unfused copy paid a private payload slot behind
       every element on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            cow_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("660000\n16\n",
                                 loop.output);
        snprintf(message, sizeof message,
                 "copy-on-write tail copy allocated %zu "
                 "objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)60000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 values snapshots of sixteen
       range-enumeration values: each snapshot is the
       array with its fused tail, where the unfused
       snapshot paid a private payload slot behind
       every value on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            values_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("320000\n", loop.output);
        snprintf(message, sizeof message,
                 "values snapshot allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)40000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
