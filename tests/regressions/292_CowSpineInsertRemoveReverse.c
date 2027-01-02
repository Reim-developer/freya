#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: the copy-on-write insert, remove, and
   reverse of a bare array retained every element on
   its own into a zeroed result, although the clone,
   share, push, pop, and sort spines already copy in
   bulk - items across in one copy, scalars riding
   untouched, string and array-like counts incremented
   in place, and an array of tuples of one length
   landing on one fresh slab with its fused tail
   instead of a private field allocation per tuple.
   Insert, remove, and reverse now copy the same spine
   under their mapping: insert opens a void slot at
   the index for the inserted element, remove copies
   every element but the one at the index, and reverse
   copies in reverse order, the tuple descriptors
   shifting past the insert slot by slab distance
   alone. Ownership is the shallow-copy ownership:
   the source stays alive until the copy returns, the
   copy owns exactly the retains it took, a place
   write through the copy lands in the copy alone,
   and an element moved out of the copy keeps the
   slab alive exactly as long as it lives.
 *
 * The teeth are the allocation bound over a
   copy-on-write insert, remove, and reverse loop
   over 64 tuples holding a range and a nested range
   enumeration field: each copy is the array, the
   slab, and the inner enumeration slots, where the
   per-element copy paid a tuple allocation behind
   every tuple on top of them. Around it, exact
   behavior on the VM and the JIT: insert at both
   ends, remove in the middle and out of bounds,
   reverse twice, an empty and a single-element
   array, escaped and reference-aliased elements
   mutated apart from the source, string, nested
   array, scalar, and shared arrays, all with no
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
    "\tRETURN MATCH w { CASE Wrap::Held(IMMUTABLE VALUE v) THEN v.x, CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN 0 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE rows: ARRAY OF (Wrap, integer) = ARRAY (Wrap::Span(1..4), 10), (Wrap::Nested(Wrap::Span(2..6)), 20), (Wrap::Held(NEW Inner(x: 9, label: \"nine\")), 30) END\n"
    "\tMUTABLE VALUE VARIABLE inserted: ARRAY OF (Wrap, integer) = rows\n"
    "\tinserted.insert(0, (Wrap::Span(0..2), 5))\n"
    "\tinserted.insert(4, (Wrap::Empty, 40))\n"
    "\tprint(len(inserted) + len(rows))\n"
    "\tprint(show((inserted AT 0).0) + (inserted AT 0).1)\n"
    "\tprint(show((inserted AT 2).0) + (inserted AT 2).1)\n"
    "\tprint(show((inserted AT 4).0) + (inserted AT 4).1)\n"
    "\tprint(show((rows AT 0).0) + (rows AT 0).1)\n"
    "\tBIND Wrap::Span(0..10) TO (inserted AT 1).0\n"
    "\tprint(show((inserted AT 1).0))\n"
    "\tprint(show((rows AT 0).0))\n"
    "\tMUTABLE VALUE VARIABLE escaped: (Wrap, integer) = inserted AT 2\n"
    "\tBIND Wrap::Span(0..1) TO escaped.0\n"
    "\tprint(show(escaped.0) + escaped.1)\n"
    "\tprint(show((inserted AT 2).0))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Wrap = (inserted AT 3).0\n"
    "\tBIND Wrap::Nested(Wrap::Span(0..8)) TO alias\n"
    "\tprint(show((inserted AT 3).0))\n"
    "\tprint(show((rows AT 2).0))\n"
    "\tMUTABLE VALUE VARIABLE removed_copy: ARRAY OF (Wrap, integer) = rows\n"
    "\tMUTABLE VALUE VARIABLE removed: (Wrap, integer) = removed_copy.remove(1).value_or((Wrap::Empty, -1))\n"
    "\tprint(show(removed.0) + removed.1)\n"
    "\tprint(len(removed_copy) + len(rows))\n"
    "\tprint(show((removed_copy AT 1).0) + (removed_copy AT 1).1)\n"
    "\tBIND Wrap::Span(0..7) TO removed.0\n"
    "\tprint(show(removed.0))\n"
    "\tprint(show((rows AT 1).0))\n"
    "\tprint(removed_copy.remove(9).value_or((Wrap::Empty, -7)).1)\n"
    "\tprint(len(removed_copy))\n"
    "\tMUTABLE VALUE VARIABLE reversed: ARRAY OF (Wrap, integer) = rows\n"
    "\treversed.reverse()\n"
    "\tprint((reversed AT 0).1 + (reversed AT 1).1 + (reversed AT 2).1)\n"
    "\tprint(show((reversed AT 0).0) + show((reversed AT 2).0))\n"
    "\tprint((rows AT 0).1 + (rows AT 2).1)\n"
    "\tBIND Wrap::Span(0..6) TO (reversed AT 2).0\n"
    "\tprint(show((reversed AT 2).0))\n"
    "\tprint(show((rows AT 0).0))\n"
    "\treversed.reverse()\n"
    "\tprint((reversed AT 0).1 + (reversed AT 2).1)\n"
    "\tMUTABLE VALUE VARIABLE popped: (Wrap, integer) = reversed.pop().value_or((Wrap::Empty, -1))\n"
    "\tprint(popped.1 + len(reversed))\n"
    "\tMUTABLE VALUE VARIABLE empty: ARRAY OF (Wrap, integer) = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE empty_alias: ARRAY OF (Wrap, integer) = empty\n"
    "\tempty_alias.insert(0, (Wrap::Span(0..3), 1))\n"
    "\tprint(len(empty_alias) + len(empty) + show((empty_alias AT 0).0))\n"
    "\tMUTABLE VALUE VARIABLE single: ARRAY OF (Wrap, integer) = empty_alias\n"
    "\tMUTABLE VALUE VARIABLE only: (Wrap, integer) = single.remove(0).value_or((Wrap::Empty, -1))\n"
    "\tprint(len(single) + len(empty_alias) + only.1)\n"
    "\tsingle.reverse()\n"
    "\tprint(len(single))\n"
    "END FUNCTION main\n"
;

static const char *behavior_expected =
    "8\n7\n1024\n40\n13\n10\n3\n21\n1004\n1008\n9\n1024\n"
    "5\n39\n7\n1004\n-7\n2\n60\n12\n40\n6\n3\n40\n32\n4\n"
    "2\n0\n";

static const char *behavior2_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE words: ARRAY OF string = ARRAY \"alpha\", \"beta\", \"gamma\" END\n"
    "\tMUTABLE VALUE VARIABLE words_copy: ARRAY OF string = words\n"
    "\twords_copy.insert(1, \"inserted\")\n"
    "\twords_copy.reverse()\n"
    "\tprint(words_copy AT 0)\n"
    "\tprint(words_copy AT 3)\n"
    "\tprint(words AT 0)\n"
    "\tprint(words_copy.remove(0).value_or(EMPTY STRING))\n"
    "\tprint(len(words_copy) + len(words))\n"
    "\tMUTABLE VALUE VARIABLE nested: ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1, 2 END, ARRAY 3 END END\n"
    "\tMUTABLE VALUE VARIABLE nested_copy: ARRAY OF (ARRAY OF integer) = nested\n"
    "\tnested_copy.insert(1, ARRAY 9, 9, 9 END)\n"
    "\tnested_copy.reverse()\n"
    "\tprint(len(nested_copy) + len(nested_copy AT 0) + (nested_copy AT 2 AT 0))\n"
    "\tprint(len(nested) + (nested AT 0 AT 0))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF (Wrap, integer) = ARRAY (Wrap::Span(1..4), 1), (Wrap::Nested(Wrap::Span(2..6)), 2) END AS SHARED ARRAY OF (Wrap, integer)\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF (Wrap, integer) = shared\n"
    "\tshared_alias.insert(1, (Wrap::Empty, 7))\n"
    "\tshared_alias.reverse()\n"
    "\tprint(len(shared) + (shared AT 0).1 + (shared AT 2).1)\n"
    "\tprint(shared_alias.remove(0).value_or((Wrap::Empty, -1)).1)\n"
    "\tprint(len(shared))\n"
    "\tMUTABLE VALUE VARIABLE numbers: ARRAY OF integer = ARRAY 1, 2, 3, 4 END\n"
    "\tMUTABLE VALUE VARIABLE numbers_copy: ARRAY OF integer = numbers\n"
    "\tnumbers_copy.insert(4, 5)\n"
    "\tnumbers_copy.remove(0)\n"
    "\tnumbers_copy.reverse()\n"
    "\tprint((numbers_copy AT 0) + (numbers_copy AT 3) + len(numbers_copy))\n"
    "\tprint((numbers AT 0) + len(numbers))\n"
    "END FUNCTION main\n"
;

static const char *behavior2_expected =
    "gamma\nalpha\nalpha\ngamma\n6\n5\n3\n6\n2\n2\n"
    "11\n5\n";

static const char *spine_loop_source =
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
    "\tWHILE i LESS THAN 64:\n"
    "\t\trows.push((Wrap::Span(i..i + 3), Wrap::Nested(Wrap::Span(1..4)), i))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 200:\n"
    "\t\tMUTABLE VALUE VARIABLE inserted: ARRAY OF (Wrap, Wrap, integer) = rows\n"
    "\t\tinserted.insert(32, (Wrap::Empty, Wrap::Empty, i))\n"
    "\t\tMUTABLE VALUE VARIABLE removed: ARRAY OF (Wrap, Wrap, integer) = rows\n"
    "\t\tBIND total + removed.remove(32).value_or((Wrap::Empty, Wrap::Empty, -1)).2 TO total\n"
    "\t\tMUTABLE VALUE VARIABLE reversed: ARRAY OF (Wrap, Wrap, integer) = rows\n"
    "\t\treversed.reverse()\n"
    "\t\tBIND total + show((inserted AT 0).0) + show((inserted AT 64).1) + (inserted AT 32).2 + len(inserted) + show((reversed AT 0).1) + (reversed AT 63).2 + len(reversed) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n"
;

void test_regression_292_cow_spine_insert_remove_reverse(
    void) {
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

    /* 200 copy-on-write inserts, removes, and reverses
       over 64 tuples holding a range and a nested range
       enumeration field: each copy is the array, the
       slab, and the inner enumeration slot behind every
       tuple, the inserted tuple and the removed option
       one slab each, where the per-element copy paid a
       tuple allocation behind every tuple it carried
       on top of the same inner slots. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            spine_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("453900\n", loop.output);
        snprintf(message, sizeof message,
                 "copy-on-write spine allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)55000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
