#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a clone of a map whose values are
   structures retained every value into its own field
   allocation, although an array of structures of one
   declaration already lands on one slab allocation
   however its copy is forced. The collection clone
   now lands map values of one declaration on one
   fresh slab of their own: two heap objects - the
   shell and the slab - however many values it holds,
   the fields copied and retained entry by entry at
   each value's own turn so the key-then-value retain
   order is unchanged, every range or
   nested-enumeration field fusing its payload slot
   into the slab tail instead of retaining behind a
   private slot per value. The slab is new storage,
   never the source storage, and it follows the value
   descriptors rather than the shell allocation, so
   growth, compaction, clear, and the shared
   conversion move or release descriptors alone and
   never repoint a field, and a value moved out by
   remove or a replacing insert keeps the slab alive
   through its own release.
 *
 * The teeth are the allocation bounds over a clone
 * loop and a copy-on-write insert loop over a
 * sixteen-value map, where each clone is the shell
 * and its slab and the unslabbed clone paid a field
 * allocation behind every value on top of it.
 * Around them, exact behavior on the VM and the JIT:
 * remove and replacing-insert escapes read and
 * written after further growth, a shared conversion
 * grown through an alias, a copy-on-write insert, a
 * values snapshot written apart from its map, an
 * entries walk, clear and reuse, a sparse tombstoned
 * source cloned, string keys, empty and single-value
 * clones, and a cycle through a shared map cloned
 * and dropped under allocation pressure, all with no
 * heap leak. */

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
    "\tMUTABLE VALUE VARIABLE copy: Map OF integer TO Node = shared.clone()\n"
    "\tRETURN len(copy) + copy.get(2).value_or(NEW Node(peer: shared, value: -1)).value\n"
    "END FUNCTION cycle_total\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\ttable.insert(1, NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert(2, NEW Cell(x: 20, span: Wrap::Nested(Wrap::Span(0..4)), label: \"b\"))\n"
    "\ttable.insert(3, NEW Cell(x: 30, span: Wrap::Held(NEW Cell(x: 5, span: Wrap::Span(0..2), label: \"i\")), label: \"c\"))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF integer TO Cell = table.clone()\n"
    "\tMUTABLE VALUE VARIABLE removed: Cell = copy.remove(1).value_or(fallback())\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tcopy.insert(100 + i, NEW Cell(x: i, span: Wrap::Span(0..2), label: \"g\"))\n"
    "\tEND\n"
    "\tBIND 99 TO removed.x\n"
    "\tprint(removed.x + show(removed.span) + len(copy) + table.get(1).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE previous: Cell = copy.insert(2, NEW Cell(x: 22, span: Wrap::Span(0..5), label: \"p\")).value_or(fallback())\n"
    "\tprint(previous.x + show(previous.span) + copy.get(2).value_or(fallback()).x + show(table.get(3).value_or(fallback()).span))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED Map OF integer TO Cell = table AS SHARED Map OF integer TO Cell\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED Map OF integer TO Cell = shared\n"
    "\tshared_alias.insert(4, NEW Cell(x: 40, span: Wrap::Span(0..6), label: \"s\"))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tshared_alias.insert(200 + i, NEW Cell(x: i, span: Wrap::Empty, label: \"h\"))\n"
    "\tEND\n"
    "\tprint(len(shared) + shared.get(4).value_or(fallback()).x + len(table))\n"
    "\tMUTABLE VALUE VARIABLE cow: Map OF integer TO Cell = table\n"
    "\tcow.insert(9, NEW Cell(x: 90, span: Wrap::Span(0..9), label: \"w\"))\n"
    "\tprint(len(cow) + len(table) + cow.get(3).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE values: ARRAY OF Cell = copy.values()\n"
    "\tBIND 77 TO values AT 0.x\n"
    "\tprint((values AT 0).x + copy.get(2).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE entries_total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE entry: (integer, Cell) IN table.entries():\n"
    "\t\tBIND entries_total + entry.0 + entry.1.x TO entries_total\n"
    "\tEND\n"
    "\tprint(entries_total)\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "154\n"
    "3051\n"
    "87\n"
    "37\n"
    "99\n"
    "66\n";

static const char *behavior2_source =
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
    "\tMUTABLE VALUE VARIABLE copy: Map OF integer TO Node = shared.clone()\n"
    "\tRETURN len(copy) + copy.get(2).value_or(NEW Node(peer: shared, value: -1)).value\n"
    "END FUNCTION cycle_total\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\ttable.insert(1, NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert(2, NEW Cell(x: 20, span: Wrap::Nested(Wrap::Span(0..4)), label: \"b\"))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF integer TO Cell = table.clone()\n"
    "\tcopy.clear()\n"
    "\tcopy.insert(1, NEW Cell(x: 7, span: Wrap::Nested(Wrap::Span(0..7)), label: \"e\"))\n"
    "\tprint(len(copy) + copy.get(1).value_or(fallback()).x + show(copy.get(1).value_or(fallback()).span))\n"
    "\tMUTABLE VALUE VARIABLE sparse: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..64:\n"
    "\t\tsparse.insert(i, NEW Cell(x: i, span: Wrap::Span(i..i + 2), label: \"s\"))\n"
    "\tEND\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..60:\n"
    "\t\tsparse.remove(i)\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE sparse_copy: Map OF integer TO Cell = sparse.clone()\n"
    "\tsparse_copy.insert(500, NEW Cell(x: 500, span: Wrap::Empty, label: \"z\"))\n"
    "\tprint(len(sparse_copy) + sparse_copy.get(63).value_or(fallback()).x + show(sparse_copy.get(63).value_or(fallback()).span) + len(sparse))\n"
    "\tMUTABLE VALUE VARIABLE words: Map OF string TO Cell = Map OF string TO Cell {}\n"
    "\twords.insert(\"one\", NEW Cell(x: 1, span: Wrap::Span(0..1), label: \"a\"))\n"
    "\twords.insert(\"two\", NEW Cell(x: 2, span: Wrap::Nested(Wrap::Span(0..2)), label: \"b\"))\n"
    "\tMUTABLE VALUE VARIABLE words_copy: Map OF string TO Cell = words.clone()\n"
    "\twords_copy.remove(\"one\")\n"
    "\tprint(len(words_copy) + words_copy.get(\"two\").value_or(fallback()).x + len(words))\n"
    "\tMUTABLE VALUE VARIABLE empty: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tMUTABLE VALUE VARIABLE empty_copy: Map OF integer TO Cell = empty.clone()\n"
    "\tempty_copy.insert(1, NEW Cell(x: 3, span: Wrap::Empty, label: \"e\"))\n"
    "\tMUTABLE VALUE VARIABLE single: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tsingle.insert(1, NEW Cell(x: 4, span: Wrap::Span(0..4), label: \"o\"))\n"
    "\tMUTABLE VALUE VARIABLE single_copy: Map OF integer TO Cell = single.clone()\n"
    "\tprint(len(empty) + len(empty_copy) + single_copy.get(1).value_or(fallback()).x + show(single_copy.get(1).value_or(fallback()).span))\n"
    "\tprint(cycle_total())\n"
    "\tMUTABLE VALUE VARIABLE pressure: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..4000:\n"
    "\t\tMUTABLE VALUE VARIABLE junk: ARRAY OF integer = ARRAY i, i + 1 END\n"
    "\t\tBIND pressure + len(junk) TO pressure\n"
    "\tEND\n"
    "\tprint(pressure)\n"
    "END FUNCTION main\n";

static const char *behavior2_expected =
    "1015\n"
    "74\n"
    "5\n"
    "9\n"
    "4\n"
    "8000\n";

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
    "\t\tMUTABLE VALUE VARIABLE copy: Map OF integer TO Cell = table.clone()\n"
    "\t\tcopy.insert(99, NEW Cell(x: 1, span: Wrap::Empty, label: \"p\"))\n"
    "\t\tBIND total + len(copy) + copy.get(3).value_or(NEW Cell(x: -1, span: Wrap::Empty, label: \"n\")).x TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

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
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO Cell = Map OF integer TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\ttable.insert(i, NEW Cell(x: i, span: Wrap::Span(i..i + 3), label: \"c\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: Map OF integer TO Cell = table\n"
    "\t\tcopy.insert(99, NEW Cell(x: 1, span: Wrap::Empty, label: \"p\"))\n"
    "\t\tBIND total + len(copy) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tprint(len(table))\n"
    "END FUNCTION main\n";

void test_regression_300_map_struct_slab(void) {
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

    /* 20000 clones of a sixteen-value map, each
       grown by one insert and read back: the shell,
       the slab, the inserted structure, and the read
       copy, where the unslabbed clone paid a field
       allocation behind every value on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            clone_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("400000\n", loop.output);
        snprintf(message, sizeof message,
                 "map structure clone allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)110000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 copy-on-write inserts into a
       sixteen-value map: the shell, the slab, and
       the inserted structure per copy. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            cow_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("340000\n16\n",
                                 loop.output);
        snprintf(message, sizeof message,
                 "copy-on-write map copy allocated "
                 "%zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)90000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
