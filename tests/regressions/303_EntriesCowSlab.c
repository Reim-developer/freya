#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a spine copy of an entries snapshot
   landed every tuple on one slab allocation and
   then retained every structure value into its own
   field allocation, although the snapshot itself
   lands those values on a second slab: cloning,
   reversing, inserting into, removing from, or
   sharing the snapshot paid a field allocation
   behind every value on top of the array and the
   tuple slab. The spine copy now lands a tuple
   field that is a structure of one declaration in
   every element on a second fresh slab of its own,
   the descriptors strided into the tuple fields:
   three heap objects - the array, the tuple slab,
   and the structure slab - however many elements
   the copy holds, the fields copied and retained
   element by element at the field's own turn so
   the retain order is unchanged, every range or
   nested-enumeration field fusing its payload
   slot into the structure slab tail and every
   such other tuple field into the tuple slab
   tail. Both slabs are new storage, never the
   source slabs, so a place write through the copy
   lands in the copy alone, and a tuple moved out
   by pop or remove keeps both slabs alive through
   its own release, the last sibling pooling each.
 *
 * The teeth are the allocation bounds over an
 * entries clone loop and a copy-on-write reverse
 * loop over a sixteen-value map, where each copy
 * is the array and its two slabs and the
 * unslabbed copy paid a field allocation behind
 * every value on top of it. Around them, exact
 * behavior on the VM and the JIT: place writes
 * through a clone and a reversed copy, pop,
 * insert, and remove escapes read and written
 * after further growth, shared conversion written
 * apart from the snapshot, a reference alias into
 * a value, a second structure field and a mixed
 * declaration keeping their private retains, a
 * cycle through a shared map cloned and dropped,
 * string and enumeration keys, empty and single
 * copies, a wide copy reversed and grown, clear
 * and reuse, and allocation pressure, all with no
 * heap leak. */


static const char *behavior_source_head =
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
    "PRIVATE STRUCTURE Other:\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Other\n"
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
    "\tMUTABLE VALUE VARIABLE copy: ARRAY OF (integer, Node) = entries.clone()\n"
    "\tRETURN len(copy) + (copy AT 1).0 + (copy AT 1).1.value\n"
    "END FUNCTION cycle_total\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\ttable.insert(1, NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert(2, NEW Cell(x: 20, span: Wrap::Nested(Wrap::Span(0..4)), label: \"b\"))\n"
    "\ttable.insert(3, NEW Cell(x: 30, span: Wrap::Held(NEW Cell(x: 5, span: Wrap::Span(0..2), label: \"i\")), label: \"c\"))\n"
    "\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Cell) = table.entries()\n";

static const char *behavior_source_tail =
    "\tMUTABLE VALUE VARIABLE cloned: ARRAY OF (integer, Cell) = entries.clone()\n"
    "\tBIND 99 TO cloned AT 0 .1.x\n"
    "\tprint((cloned AT 0).0 + (cloned AT 0).1.x + show((cloned AT 0).1.span) + (entries AT 0).1.x + len(cloned))\n"
    "\tMUTABLE VALUE VARIABLE reversed: ARRAY OF (integer, Cell) = entries\n"
    "\treversed.reverse()\n"
    "\tBIND 88 TO reversed AT 0 .1.x\n"
    "\tprint((reversed AT 0).1.x + (reversed AT 2).1.x + (entries AT 2).1.x + table.get(1).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE popped_copy: ARRAY OF (integer, Cell) = entries.clone()\n"
    "\tMUTABLE VALUE VARIABLE popped: (integer, Cell) = popped_copy.pop().value_or((0, fallback()))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpopped_copy.push((100 + i, NEW Cell(x: i, span: Wrap::Span(0..2), label: \"g\")))\n"
    "\tEND\n"
    "\tBIND 55 TO popped.1.x\n"
    "\tprint(popped.0 + popped.1.x + show(popped.1.span) + (popped_copy AT 0).1.x + len(popped_copy) + len(entries))\n"
    "\tMUTABLE VALUE VARIABLE inserted: ARRAY OF (integer, Cell) = entries\n"
    "\tinserted.insert(1, (9, NEW Cell(x: 90, span: Wrap::Span(0..9), label: \"s\")))\n"
    "\tBIND 66 TO inserted AT 2 .1.x\n"
    "\tprint(len(inserted) + (inserted AT 1).1.x + (inserted AT 2).1.x + (entries AT 1).1.x)\n"
    "\tMUTABLE VALUE VARIABLE removed_copy: ARRAY OF (integer, Cell) = entries\n"
    "\tMUTABLE VALUE VARIABLE removed: (integer, Cell) = removed_copy.remove(1).value_or((0, fallback()))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tremoved_copy.push((200 + i, NEW Cell(x: i, span: Wrap::Nested(Wrap::Span(0..7)), label: \"h\")))\n"
    "\tEND\n"
    "\tprint(removed.0 + removed.1.x + show(removed.1.span) + (removed_copy AT 0).1.x + len(removed_copy) + len(entries))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED ARRAY OF (integer, Cell) = entries AS SHARED ARRAY OF (integer, Cell)\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF (integer, Cell) = shared\n"
    "\tshared_alias.push((9, NEW Cell(x: 90, span: Wrap::Span(0..9), label: \"s\")))\n"
    "\tBIND 44 TO shared_alias AT 1 .1.x\n"
    "\tprint((shared AT 1).1.x + len(shared) + (entries AT 1).1.x)\n"
    "\tMUTABLE REFERENCE VARIABLE alias: Cell = cloned AT 2 .1\n"
    "\tBIND 33 TO alias.x\n"
    "\tprint(alias.x + (cloned AT 2).1.x + (entries AT 2).1.x)\n"
    "\tMUTABLE VALUE VARIABLE pairs: ARRAY OF (Cell, Cell) = ARRAY (NEW Cell(x: 1, span: Wrap::Span(0..1), label: \"p\"), NEW Cell(x: 2, span: Wrap::Span(0..2), label: \"q\")), (NEW Cell(x: 3, span: Wrap::Span(0..3), label: \"r\"), NEW Cell(x: 4, span: Wrap::Span(0..4), label: \"t\")) END\n"
    "\tMUTABLE VALUE VARIABLE pairs_copy: ARRAY OF (Cell, Cell) = pairs.clone()\n"
    "\tBIND 70 TO pairs_copy AT 1 .0.x\n"
    "\tBIND 80 TO pairs_copy AT 1 .1.x\n"
    "\tprint((pairs_copy AT 1).0.x + (pairs_copy AT 1).1.x + (pairs AT 1).0.x + (pairs AT 1).1.x)\n"
    "\tMUTABLE VALUE VARIABLE mixed: ARRAY OF (integer, Other) = ARRAY (1, NEW Other(y: 5)), (2, NEW Other(y: 6)) END\n"
    "\tMUTABLE VALUE VARIABLE mixed_copy: ARRAY OF (integer, Other) = mixed.clone()\n"
    "\tBIND 50 TO mixed_copy AT 0 .1.y\n"
    "\tprint((mixed_copy AT 0).1.y + (mixed AT 0).1.y + len(mixed_copy))\n"
    "\tprint(cycle_total())\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "116\n"
    "138\n"
    "2118\n"
    "180\n"
    "1081\n"
    "68\n"
    "96\n"
    "157\n"
    "57\n"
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
    "\tMUTABLE VALUE VARIABLE wide: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..24:\n"
    "\t\twide.insert(i, NEW Cell(x: i, span: Wrap::Span(i..i + 2), label: \"w\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE wide_copy: ARRAY OF (integer, Cell) = wide.entries().clone()\n"
    "\twide_copy.reverse()\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\twide_copy.push((100 + i, NEW Cell(x: i, span: Wrap::Span(0..9), label: \"g\")))\n"
    "\tEND\n"
    "\tprint((wide_copy AT 0).1.x + (wide_copy AT 23).1.x + len(wide_copy) + len(wide))\n"
    "\tMUTABLE VALUE VARIABLE words: Map OF string TO Cell = Map OF string TO Cell {}\n"
    "\twords.insert(\"one\", NEW Cell(x: 1, span: Wrap::Span(0..1), label: \"a\"))\n"
    "\twords.insert(\"two\", NEW Cell(x: 2, span: Wrap::Nested(Wrap::Span(0..2)), label: \"b\"))\n"
    "\tMUTABLE VALUE VARIABLE word_copy: ARRAY OF (string, Cell) = words.entries().clone()\n"
    "\tBIND 44 TO word_copy AT 0 .1.x\n"
    "\tprint(len(word_copy) + (word_copy AT 0).1.x + (word_copy AT 1).1.x + show((word_copy AT 1).1.span))\n"
    "\tMUTABLE VALUE VARIABLE keyed: ARRAY OF (Wrap, Cell) = ARRAY (Wrap::Span(0..3), NEW Cell(x: 7, span: Wrap::Span(0..1), label: \"k\")), (Wrap::Nested(Wrap::Span(0..2)), NEW Cell(x: 8, span: Wrap::Empty, label: \"l\")) END\n"
    "\tMUTABLE VALUE VARIABLE keyed_copy: ARRAY OF (Wrap, Cell) = keyed.clone()\n"
    "\tBIND 70 TO keyed_copy AT 1 .1.x\n"
    "\tprint(show((keyed_copy AT 0).0) + show((keyed_copy AT 1).0) + (keyed_copy AT 1).1.x + (keyed AT 1).1.x)\n"
    "\tMUTABLE VALUE VARIABLE single: ARRAY OF (integer, Cell) = ARRAY (1, NEW Cell(x: 4, span: Wrap::Span(0..4), label: \"o\")) END\n"
    "\tMUTABLE VALUE VARIABLE single_copy: ARRAY OF (integer, Cell) = single.clone()\n"
    "\tBIND 40 TO single_copy AT 0 .1.x\n"
    "\tprint(len(single_copy) + (single_copy AT 0).1.x + (single AT 0).1.x + show((single_copy AT 0).1.span))\n"
    "\tMUTABLE VALUE VARIABLE cleared: ARRAY OF (integer, Cell) = wide.entries().clone()\n"
    "\tcleared.clear()\n"
    "\tcleared.push((7, NEW Cell(x: 7, span: Wrap::Nested(Wrap::Span(0..7)), label: \"c\")))\n"
    "\tprint(len(cleared) + (cleared AT 0).1.x + show((cleared AT 0).1.span))\n"
    "\tMUTABLE VALUE VARIABLE pressure: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..4000:\n"
    "\t\tMUTABLE VALUE VARIABLE junk: ARRAY OF (integer, Cell) = wide.entries().clone()\n"
    "\t\tBIND pressure + len(junk) TO pressure\n"
    "\tEND\n"
    "\tprint(pressure)\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "111\n"
    "1050\n"
    "1083\n"
    "49\n"
    "1015\n"
    "96000\n";

static const char *clone_loop_source =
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
    "\t\tMUTABLE VALUE VARIABLE copy: ARRAY OF (integer, Cell) = table.entries().clone()\n"
    "\t\tBIND total + len(copy) + (copy AT 3).1.x TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *reverse_loop_source =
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
    "\tMUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Cell) = table.entries()\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: ARRAY OF (integer, Cell) = entries\n"
    "\t\tcopy.reverse()\n"
    "\t\tBIND total + len(copy) + (copy AT 3).1.x TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";


static const char *behavior_source_joined(void) {
    static char buffer[8192];
    snprintf(buffer, sizeof buffer, "%s%s",
             behavior_source_head, behavior_source_tail);
    return buffer;
}

void test_regression_303_entries_cow_slab(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source_joined(), jit_enabled, 1);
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
       map, each cloned and read back: the array
       and its two slabs per snapshot and per
       clone, where the unslabbed clone paid a
       field allocation behind every value on top
       of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            clone_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("380000\n", loop.output);
        snprintf(message, sizeof message,
                 "entries clone allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)200000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 copy-on-write reverses of one entries
       snapshot: the array and its two slabs per
       copy, where the unslabbed copy paid a field
       allocation behind every value on top of
       it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            reverse_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("560000\n", loop.output);
        snprintf(message, sizeof message,
                 "entries reverse allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)120000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
