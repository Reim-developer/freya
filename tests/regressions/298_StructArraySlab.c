#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a copy-on-write spine copy of an array
   of structures retained every element into its own
   field allocation, and a keys, values, or elements
   snapshot of structures did the same, although an
   array of tuples of one length already lands on one
   slab allocation however its copy is forced. The
   spine copy and the snapshot now land an array of
   structures of one declaration on one slab of their
   own: two heap objects - the array and the slab -
   however many structures it holds, the fields
   copied structure by structure in destination order
   and retained in place across the slab, every range
   or nested-enumeration field fusing its payload
   slot into the slab tail instead of retaining
   behind a private slot per structure. The slab is
   new storage, never the source storage, so a place
   write through the copy lands in the copy alone, a
   structure moved out keeps the slab alive through
   its own release, and the last sibling pools it.
 *
 * The teeth are the allocation bounds over a
 * copy-on-write push and reverse loop over a
 * sixteen-structure array and over a values snapshot
 * loop over sixteen structure values, where each
 * copy is the array and its slab and the unslabbed
 * copy paid a field allocation behind every
 * structure on top of it. Around them, exact
 * behavior on the VM and the JIT: push, insert at
 * both ends, remove, reverse, and pop escapes read
 * after further growth, a place write through the
 * copy, a reference alias written after growth, a
 * clone and a shared conversion mutated apart from
 * their source, a values snapshot mutated apart from
 * its map, a twenty-four-structure array reversed
 * and grown, sort, iteration over a clone, and an
 * empty array copied, cleared, and reused, all with
 * no heap leak. */

static const char *behavior_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE base: ARRAY OF Cell = ARRAY NEW Cell(x: 1, span: Wrap::Span(0..3), label: \"a\"), NEW Cell(x: 2, span: Wrap::Nested(Wrap::Span(0..4)), label: \"bb\"), NEW Cell(x: 3, span: Wrap::Empty, label: \"ccc\"), NEW Cell(x: 4, span: Wrap::Span(0..5), label: \"dddd\") END\n"
    "\tMUTABLE VALUE VARIABLE pushed: ARRAY OF Cell = base\n"
    "\tpushed.push(NEW Cell(x: 5, span: Wrap::Span(0..6), label: \"e\"))\n"
    "\tBIND 40 TO pushed AT 0.x\n"
    "\tprint((pushed AT 0).x + (base AT 0).x + show((pushed AT 1).span) + len(pushed) + len(base))\n"
    "\tMUTABLE VALUE VARIABLE inserted: ARRAY OF Cell = base\n"
    "\tinserted.insert(0, NEW Cell(x: 9, span: Wrap::Span(0..9), label: \"z\"))\n"
    "\tinserted.insert(5, NEW Cell(x: 8, span: Wrap::Span(0..8), label: \"y\"))\n"
    "\tprint((inserted AT 0).x + (inserted AT 1).x + (inserted AT 5).x + len(inserted))\n"
    "\tMUTABLE VALUE VARIABLE removed_copy: ARRAY OF Cell = base\n"
    "\tMUTABLE VALUE VARIABLE removed: Cell = removed_copy.remove(1).value_or(NEW Cell(x: -1, span: Wrap::Empty, label: \"n\"))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tremoved_copy.push(NEW Cell(x: i, span: Wrap::Span(0..2), label: \"g\"))\n"
    "\tEND\n"
    "\tprint(removed.x + show(removed.span) + (removed_copy AT 0).x + len(removed_copy) + len(base))\n"
    "\tMUTABLE VALUE VARIABLE reversed: ARRAY OF Cell = base\n"
    "\treversed.reverse()\n"
    "\tprint((reversed AT 0).x + (reversed AT 3).x + (base AT 0).x)\n"
    "\tMUTABLE VALUE VARIABLE popped_copy: ARRAY OF Cell = pushed\n"
    "\tMUTABLE VALUE VARIABLE popped: Cell = popped_copy.pop().value_or(NEW Cell(x: -1, span: Wrap::Empty, label: \"n\"))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpopped_copy.push(NEW Cell(x: i, span: Wrap::Nested(Wrap::Span(0..7)), label: \"h\"))\n"
    "\tEND\n"
    "\tprint(popped.x + show(popped.span) + (popped_copy AT 0).x + len(popped_copy))\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Cell = pushed AT 2\n"
    "\tBIND 30 TO alias.x\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpushed.push(NEW Cell(x: i, span: Wrap::Empty, label: \"i\"))\n"
    "\tEND\n"
    "\tprint(alias.x + (pushed AT 2).x + (base AT 2).x + len(pushed))\n"
    "\tMUTABLE VALUE VARIABLE cloned: ARRAY OF Cell = base.clone()\n"
    "\tBIND 70 TO cloned AT 3.x\n"
    "\tprint((cloned AT 3).x + (base AT 3).x + len(cloned))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF Cell = base AS SHARED ARRAY OF Cell\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF Cell = shared\n"
    "\tshared_alias.push(NEW Cell(x: 6, span: Wrap::Span(0..2), label: \"s\"))\n"
    "\tBIND 60 TO shared_alias AT 0.x\n"
    "\tprint((shared AT 0).x + len(shared) + (base AT 0).x)\n"
    "\tMUTABLE VALUE VARIABLE unsorted: ARRAY OF Cell = ARRAY NEW Cell(x: 2, span: Wrap::Empty, label: \"u\"), NEW Cell(x: 9, span: Wrap::Empty, label: \"v\"), NEW Cell(x: 5, span: Wrap::Empty, label: \"w\") END\n"
    "\tMUTABLE VALUE VARIABLE sorted: ARRAY OF Cell = unsorted.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE a: Cell, IMMUTABLE VALUE b: Cell) RETURNS IMMUTABLE VALUE integer THEN b.x - a.x)\n"
    "\tprint((sorted AT 0).x + (sorted AT 2).x + (base AT 0).x)\n"
    "\tMUTABLE VALUE VARIABLE iter_total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE c: Cell IN base.clone():\n"
    "\t\tBIND iter_total + c.x + show(c.span) TO iter_total\n"
    "\tEND\n"
    "\tprint(iter_total)\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "1054\n"
    "24\n"
    "1054\n"
    "6\n"
    "95\n"
    "108\n"
    "78\n"
    "66\n"
    "12\n"
    "1021\n";

static const char *behavior2_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\ttable.insert(1, NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert(2, NEW Cell(x: 20, span: Wrap::Nested(Wrap::Span(0..4)), label: \"b\"))\n"
    "\ttable.insert(3, NEW Cell(x: 30, span: Wrap::Empty, label: \"c\"))\n"
    "\tMUTABLE VALUE VARIABLE values: ARRAY OF Cell = table.values()\n"
    "\tBIND 99 TO values AT 0.x\n"
    "\tvalues.push(NEW Cell(x: 40, span: Wrap::Span(0..2), label: \"d\"))\n"
    "\tprint((values AT 0).x + (values AT 1).x + show((values AT 1).span) + table.get(1).value_or(NEW Cell(x: -1, span: Wrap::Empty, label: \"n\")).x + len(values))\n"
    "\tMUTABLE VALUE VARIABLE keys: ARRAY OF integer = table.keys()\n"
    "\tprint((keys AT 0) + (keys AT 2) + len(keys))\n"
    "\tMUTABLE VALUE VARIABLE empty: ARRAY OF Cell = ARRAY END\n"
    "\tMUTABLE VALUE VARIABLE empty_copy: ARRAY OF Cell = empty\n"
    "\tempty_copy.push(NEW Cell(x: 7, span: Wrap::Span(0..7), label: \"e\"))\n"
    "\tprint((empty_copy AT 0).x + len(empty) + len(empty_copy))\n"
    "\tempty_copy.clear()\n"
    "\tempty_copy.push(NEW Cell(x: 8, span: Wrap::Nested(Wrap::Span(0..4)), label: \"f\"))\n"
    "\tprint((empty_copy AT 0).x + show((empty_copy AT 0).span) + len(empty_copy))\n"
    "\tMUTABLE VALUE VARIABLE wide: ARRAY OF Cell = ARRAY END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..24:\n"
    "\t\twide.push(NEW Cell(x: i, span: Wrap::Span(i..i + 2), label: \"w\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE wide_copy: ARRAY OF Cell = wide\n"
    "\twide_copy.reverse()\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\twide_copy.push(NEW Cell(x: 100 + i, span: Wrap::Span(0..9), label: \"g\"))\n"
    "\tEND\n"
    "\tprint((wide_copy AT 0).x + (wide_copy AT 23).x + len(wide_copy) + len(wide))\n"
    "\tMUTABLE VALUE VARIABLE same: ARRAY OF Cell = ARRAY NEW Cell(x: 1, span: Wrap::Span(0..3), label: \"a\"), NEW Cell(x: 2, span: Wrap::Empty, label: \"b\") END\n"
    "\tMUTABLE VALUE VARIABLE same_copy: ARRAY OF Cell = same.clone()\n"
    "\tBIND 50 TO same_copy AT 0.x\n"
    "\tprint((same AT 0).x + (same_copy AT 0).x)\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "1137\n"
    "7\n"
    "8\n"
    "1013\n"
    "111\n"
    "51\n";

static const char *cow_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE base: ARRAY OF Cell = ARRAY END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\tbase.push(NEW Cell(x: i, span: Wrap::Span(i..i + 3), label: \"c\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE alias: ARRAY OF Cell = base\n"
    "\t\talias.push(NEW Cell(x: 1, span: Wrap::Empty, label: \"p\"))\n"
    "\t\tBIND total + len(alias) + (alias AT 3).x TO total\n"
    "\t\tMUTABLE VALUE VARIABLE alias2: ARRAY OF Cell = base\n"
    "\t\talias2.reverse()\n"
    "\t\tBIND total + len(alias2) + (alias2 AT 0).x TO total\n"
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
    "PRIVATE STRUCTURE Cell:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\ttable.insert(i, NEW Cell(x: i, span: Wrap::Span(i..i + 3), label: \"c\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE values: ARRAY OF Cell = table.values()\n"
    "\t\tBIND total + len(values) + (values AT 3).x TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

void test_regression_298_struct_array_slab(void) {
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
       a sixteen-structure array: each copy is the
       array and its slab, where the unslabbed copy
       paid a field allocation behind every structure
       on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            cow_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1020000\n16\n",
                                 loop.output);
        snprintf(message, sizeof message,
                 "copy-on-write structure copy allocated "
                 "%zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)140000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 values snapshots of sixteen structure
       values: each snapshot is the array and its
       slab, where the unslabbed snapshot paid a field
       allocation behind every value on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            values_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("380000\n", loop.output);
        snprintf(message, sizeof message,
                 "values snapshot allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)60000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
