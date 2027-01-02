#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: an entries snapshot of a map whose
   values are structures of one declaration landed
   every tuple on one slab allocation and then
   retained every structure into its own field
   allocation, although a values snapshot and a map
   clone already land such structures on one slab
   however their copy is forced. The entries
   snapshot now lands the values on a second fresh
   slab of their own, the descriptors strided into
   the tuple fields: three heap objects - the array,
   the tuple slab, and the structure slab - however
   many entries it holds, the fields copied and
   retained entry by entry at each value's own turn
   so the key-then-value retain order is unchanged,
   every range or nested-enumeration field fusing
   its payload slot into the structure slab tail and
   every such key into the tuple slab tail instead
   of retaining behind a private slot per entry.
   Both slabs are new storage, never the source
   storage, so a place write through the snapshot
   lands in the snapshot alone, and a tuple moved
   out by pop or remove keeps both slabs alive
   through its own release, the last sibling pooling
   each.
 *
 * The teeth are the allocation bounds over an
 * entries loop and an entries pop-and-push loop
 * over a sixteen-value map, where each snapshot is
 * the array and its two slabs and the unslabbed
 * snapshot paid a field allocation behind every
 * value on top of it. Around them, exact behavior
 * on the VM and the JIT: a place write through the
 * snapshot, pop and remove escapes read and written
 * after further growth, reverse, clone, and shared
 * conversion written apart from the snapshot, a
 * reference alias into a value, a cycle through a
 * shared map snapshotted and dropped, a sparse
 * tombstoned source, string keys, empty and
 * single-value snapshots, a wide snapshot reversed
 * and grown, clear and reuse, and allocation
 * pressure, all with no heap leak. */


static const char *behavior_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "\tSpan(range)\n"
    "\tNested(Wrap)\n"
    "\tHeld(Cell)\n"
    "\tEmpty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD peer: SHARED Map OF integer TO Node\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "\tRETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Held(IMMUTABLE VALUE c) THEN c.x + 2000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION fallback() RETURNS IMMUTABLE VALUE Cell:\n"
    "\tRETURN NEW Cell(x: -1, span: Wrap::Empty, label: \"n\")\n"
    "END FUNCTION fallback\n"
    "\n"
    "PRIVATE FUNCTION cycle_total() RETURNS IMMUTABLE VALUE integer:\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED Map OF integer TO Node = Map OF integer TO Node {} AS SHARED Map OF integer TO Node\n"
    "\tMUTABLE VALUE VARIABLE alias: SHARED Map OF integer TO Node = shared\n"
    "\talias.insert(1, NEW Node(peer: shared, value: 1))\n"
    "\talias.insert(2, NEW Node(peer: shared, value: 2))\n"
    "\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Node) = shared.entries()\n"
    "\tRETURN len(entries) + (entries AT 1).0 + (entries AT 1).1.value\n"
    "END FUNCTION cycle_total\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\ttable.insert(1, NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert(2, NEW Cell(x: 20, span: Wrap::Nested(Wrap::Span(0..4)), label: \"b\"))\n"
    "\ttable.insert(3, NEW Cell(x: 30, span: Wrap::Held(NEW Cell(x: 5, span: Wrap::Span(0..2), label: \"i\")), label: \"c\"))\n"
    "\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Cell) = table.entries()\n"
    "\tBIND 99 TO entries AT 0 .1.x\n"
    "\tprint((entries AT 0).0 + (entries AT 0).1.x + show((entries AT 0).1.span) + table.get(1).value_or(fallback()).x + len(entries))\n"
    "\tMUTABLE VALUE VARIABLE popped_copy: ARRAY OF (integer, Cell) = entries\n"
    "\tMUTABLE VALUE VARIABLE popped: (integer, Cell) = popped_copy.pop().value_or((0, fallback()))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpopped_copy.push((100 + i, NEW Cell(x: i, span: Wrap::Span(0..2), label: \"g\")))\n"
    "\tEND\n"
    "\tBIND 55 TO popped.1.x\n"
    "\tprint(popped.0 + popped.1.x + show(popped.1.span) + (popped_copy AT 0).1.x + len(popped_copy) + len(entries))\n"
    "\tMUTABLE VALUE VARIABLE removed_copy: ARRAY OF (integer, Cell) = table.entries()\n"
    "\tMUTABLE VALUE VARIABLE removed: (integer, Cell) = removed_copy.remove(1).value_or((0, fallback()))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tremoved_copy.push((200 + i, NEW Cell(x: i, span: Wrap::Nested(Wrap::Span(0..7)), label: \"h\")))\n"
    "\tEND\n"
    "\tprint(removed.0 + removed.1.x + show(removed.1.span) + (removed_copy AT 0).1.x + len(removed_copy))\n"
    "\tMUTABLE VALUE VARIABLE reversed: ARRAY OF (integer, Cell) = table.entries()\n"
    "\treversed.reverse()\n"
    "\tprint((reversed AT 0).1.x + (reversed AT 2).1.x + table.get(1).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE cloned: ARRAY OF (integer, Cell) = entries.clone()\n"
    "\tBIND 77 TO cloned AT 1 .1.x\n"
    "\tprint((cloned AT 1).1.x + (entries AT 1).1.x + len(cloned))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF (integer, Cell) = entries AS SHARED ARRAY OF (integer, Cell)\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF (integer, Cell) = shared\n"
    "\tshared_alias.push((9, NEW Cell(x: 90, span: Wrap::Span(0..9), label: \"s\")))\n"
    "\tBIND 66 TO shared_alias AT 1 .1.x\n"
    "\tprint((shared AT 1).1.x + len(shared) + (entries AT 1).1.x)\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Cell = entries AT 2 .1\n"
    "\tBIND 33 TO alias.x\n"
    "\tprint(alias.x + (entries AT 2).1.x + table.get(3).value_or(fallback()).x)\n"
    "\tprint(cycle_total())\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "116\n"
    "2207\n"
    "1078\n"
    "50\n"
    "100\n"
    "90\n"
    "96\n"
    "6\n";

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
    "\tMUTABLE VALUE VARIABLE sparse: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..64:\n"
    "\t\tsparse.insert(i, NEW Cell(x: i, span: Wrap::Span(i..i + 2), label: \"s\"))\n"
    "\tEND\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..60:\n"
    "\t\tsparse.remove(i)\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE sparse_entries: ARRAY OF (integer, Cell) = sparse.entries()\n"
    "\tBIND 500 TO sparse_entries AT 3 .1.x\n"
    "\tprint(len(sparse_entries) + (sparse_entries AT 0).0 + (sparse_entries AT 3).1.x + sparse.get(63).value_or(NEW Cell(x: -1, span: Wrap::Empty, label: \"n\")).x + len(sparse))\n"
    "\tMUTABLE VALUE VARIABLE words: Map OF string TO Cell = Map OF string TO Cell {}\n"
    "\twords.insert(\"one\", NEW Cell(x: 1, span: Wrap::Span(0..1), label: \"a\"))\n"
    "\twords.insert(\"two\", NEW Cell(x: 2, span: Wrap::Nested(Wrap::Span(0..2)), label: \"b\"))\n"
    "\tMUTABLE VALUE VARIABLE word_entries: ARRAY OF (string, Cell) = words.entries()\n"
    "\tBIND 44 TO word_entries AT 0 .1.x\n"
    "\tprint(len(word_entries) + (word_entries AT 0).1.x + (word_entries AT 1).1.x + show((word_entries AT 1).1.span))\n"
    "\tMUTABLE VALUE VARIABLE empty: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tMUTABLE VALUE VARIABLE empty_entries: ARRAY OF (integer, Cell) = empty.entries()\n"
    "\tempty_entries.push((1, NEW Cell(x: 3, span: Wrap::Empty, label: \"e\")))\n"
    "\tMUTABLE VALUE VARIABLE single: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tsingle.insert(1, NEW Cell(x: 4, span: Wrap::Span(0..4), label: \"o\"))\n"
    "\tMUTABLE VALUE VARIABLE single_entries: ARRAY OF (integer, Cell) = single.entries()\n"
    "\tprint(len(empty_entries) + (empty_entries AT 0).1.x + len(single_entries) + (single_entries AT 0).1.x + show((single_entries AT 0).1.span))\n"
    "\tMUTABLE VALUE VARIABLE wide: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..24:\n"
    "\t\twide.insert(i, NEW Cell(x: i, span: Wrap::Span(i..i + 2), label: \"w\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE wide_entries: ARRAY OF (integer, Cell) = wide.entries()\n"
    "\twide_entries.reverse()\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\twide_entries.push((100 + i, NEW Cell(x: i, span: Wrap::Span(0..9), label: \"g\")))\n"
    "\tEND\n"
    "\tprint((wide_entries AT 0).1.x + (wide_entries AT 23).1.x + len(wide_entries) + len(wide))\n"
    "\tMUTABLE VALUE VARIABLE cleared: ARRAY OF (integer, Cell) = wide.entries()\n"
    "\tcleared.clear()\n"
    "\tcleared.push((7, NEW Cell(x: 7, span: Wrap::Nested(Wrap::Span(0..7)), label: \"c\")))\n"
    "\tprint(len(cleared) + (cleared AT 0).1.x + show((cleared AT 0).1.span))\n"
    "\tMUTABLE VALUE VARIABLE pressure: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..4000:\n"
    "\t\tMUTABLE VALUE VARIABLE junk: ARRAY OF integer = ARRAY i, i + 1 END\n"
    "\t\tBIND pressure + len(junk) TO pressure\n"
    "\tEND\n"
    "\tprint(pressure)\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "631\n"
    "1050\n"
    "13\n"
    "111\n"
    "1015\n"
    "8000\n";

static const char *entries_loop_source =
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
    "\t\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Cell) = table.entries()\n"
    "\t\tBIND total + len(entries) + (entries AT 3).1.x TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *escape_loop_source =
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
    "\t\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Cell) = table.entries()\n"
    "\t\tMUTABLE VALUE VARIABLE popped: (integer, Cell) = entries.pop().value_or((0, NEW Cell(x: -1, span: Wrap::Empty, label: \"n\")))\n"
    "\t\tentries.push((99, NEW Cell(x: 1, span: Wrap::Empty, label: \"p\")))\n"
    "\t\tBIND total + len(entries) + popped.1.x TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";


void test_regression_301_entries_struct_slab(void) {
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

    /* 20000 entries snapshots of a sixteen-value
       map, each read back: the array, the tuple
       slab, and the structure slab per snapshot,
       where the unslabbed snapshot paid a field
       allocation behind every value on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            entries_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("380000\n", loop.output);
        snprintf(message, sizeof message,
                 "entries structure snapshot allocated "
                 "%zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)80000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 entries snapshots each popped and grown
       by one push: the array and its two slabs, the
       pop and fallback copies, the growth array, and
       the pushed tuple and structure per snapshot,
       where the unslabbed snapshot paid a field
       allocation behind every value on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            escape_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("620000\n", loop.output);
        snprintf(message, sizeof message,
                 "entries escape snapshot allocated "
                 "%zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)260000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
