#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a clone of a map with tuple keys
   retained every key into its own field allocation,
   and a clone of a map with tuple values or a set
   of tuples did the same behind every value or
   element, although a tuple array copy and a map
   clone of structure values already land on one
   slab allocation however the copy is forced. The
   collection clone now prescans each entry slot on
   its own shape: tuple keys, set elements, and
   tuple values of one length land on one fresh
   slab, structure values of one declaration on
   theirs, at most three heap objects - the shell
   and one slab per entry slot - however many
   entries the clone holds, the fields copied and
   retained entry by entry at each slot's own turn
   so the key-then-value retain order is unchanged,
   every range or nested-enumeration field fusing
   its payload slot into its slab tail. Each slab
   is new storage, never the source storage, so a
   key hashes and compares by the same fields, a
   write through a value of the clone lands in the
   clone alone, and the descriptors sit in the
   entry slots with the slabs following them, so
   growth, compaction, clear, and the shared
   conversion move or release descriptors alone
   and a value moved out by remove or a replacing
   insert, or a key released by remove, keeps its
   slab alive through its own release. A mixed
   slot, a single entry, and a count past a slab
   distance bound keep the bulk retain for that
   slot.
 *
 * The teeth are the allocation bounds over a clone
 * loop over a sixteen-entry tuple-key map with
 * structure values, where each clone is the shell
 * and its two slabs and the unslabbed clone paid a
 * field allocation behind every key on top of it,
 * and over tuple-value and tuple-set clone loops,
 * where each clone is the shell and its slab.
 * Around them, exact behavior on the VM and the
 * JIT: remove and replacing-insert escapes read
 * and written after further growth, a shared
 * conversion and a copy-on-write insert grown
 * apart from the source, tuple values and set
 * elements removed and regrown, enumeration keys
 * fusing into the key slab tail, a nested tuple
 * key, a sparse tombstoned source cloned, clear
 * and reuse, empty and single clones, a values
 * snapshot written apart from its map, keys and
 * entries walks, a cycle through a shared
 * tuple-key map cloned and dropped, and allocation
 * pressure, all with no heap leak. */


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
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD peer: SHARED Map OF (integer, string) TO Node\n"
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
    "\tMUTABLE VALUE VARIABLE shared: SHARED Map OF (integer, string) TO Node = Map OF (integer, string) TO Node {} AS SHARED Map OF (integer, string) TO Node\n"
    "\tMUTABLE VALUE VARIABLE alias: SHARED Map OF (integer, string) TO Node = shared\n"
    "\talias.insert((1, \"a\"), NEW Node(peer: shared, value: 1))\n"
    "\talias.insert((2, \"b\"), NEW Node(peer: shared, value: 2))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF (integer, string) TO Node = shared.clone()\n"
    "\tRETURN len(copy) + copy.get((2, \"b\")).value_or(NEW Node(peer: shared, value: -1)).value\n"
    "END FUNCTION cycle_total\n"
    "\n";

static const char *behavior_source_tail =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF (integer, string) TO Cell = Map OF (integer, string) TO Cell {}\n"
    "\ttable.insert((1, \"a\"), NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert((2, \"b\"), NEW Cell(x: 20, span: Wrap::Nested(Wrap::Span(0..4)), label: \"b\"))\n"
    "\ttable.insert((3, \"c\"), NEW Cell(x: 30, span: Wrap::Held(NEW Cell(x: 5, span: Wrap::Span(0..2), label: \"i\")), label: \"c\"))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF (integer, string) TO Cell = table.clone()\n"
    "\tMUTABLE VALUE VARIABLE removed: Cell = copy.remove((1, \"a\")).value_or(fallback())\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tcopy.insert((100 + i, \"g\"), NEW Cell(x: i, span: Wrap::Span(0..2), label: \"g\"))\n"
    "\tEND\n"
    "\tBIND 99 TO removed.x\n"
    "\tprint(removed.x + show(removed.span) + len(copy) + table.get((1, \"a\")).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE previous: Cell = copy.insert((2, \"b\"), NEW Cell(x: 22, span: Wrap::Span(0..5), label: \"p\")).value_or(fallback())\n"
    "\tprint(previous.x + show(previous.span) + copy.get((2, \"b\")).value_or(fallback()).x + show(table.get((3, \"c\")).value_or(fallback()).span))\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED Map OF (integer, string) TO Cell = table AS SHARED Map OF (integer, string) TO Cell\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED Map OF (integer, string) TO Cell = shared\n"
    "\tshared_alias.insert((4, \"d\"), NEW Cell(x: 40, span: Wrap::Span(0..6), label: \"s\"))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tshared_alias.insert((200 + i, \"h\"), NEW Cell(x: i, span: Wrap::Empty, label: \"h\"))\n"
    "\tEND\n"
    "\tprint(len(shared) + shared.get((4, \"d\")).value_or(fallback()).x + len(table))\n"
    "\tMUTABLE VALUE VARIABLE cow: Map OF (integer, string) TO Cell = table\n"
    "\tcow.insert((9, \"w\"), NEW Cell(x: 90, span: Wrap::Span(0..9), label: \"w\"))\n"
    "\tprint(len(cow) + len(table) + cow.get((3, \"c\")).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE pairs: Map OF integer TO (integer, Wrap) = Map OF integer TO (integer, Wrap) {}\n"
    "\tpairs.insert(1, (10, Wrap::Span(0..3)))\n"
    "\tpairs.insert(2, (20, Wrap::Nested(Wrap::Span(0..4))))\n"
    "\tMUTABLE VALUE VARIABLE pairs_copy: Map OF integer TO (integer, Wrap) = pairs.clone()\n"
    "\tpairs_copy.insert(1, (11, Wrap::Span(0..7)))\n"
    "\tpairs_copy.remove(2)\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tpairs_copy.insert(100 + i, (i, Wrap::Empty))\n"
    "\tEND\n"
    "\tprint(len(pairs_copy) + pairs_copy.get(1).value_or((0, Wrap::Empty)).0 + show(pairs_copy.get(1).value_or((0, Wrap::Empty)).1) + pairs.get(2).value_or((0, Wrap::Empty)).0 + show(pairs.get(2).value_or((0, Wrap::Empty)).1))\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF (integer, string) = Set OF (integer, string) {}\n"
    "\tseen.add((1, \"a\"))\n"
    "\tseen.add((2, \"b\"))\n"
    "\tseen.add((3, \"c\"))\n"
    "\tMUTABLE VALUE VARIABLE seen_copy: Set OF (integer, string) = seen.clone()\n"
    "\tseen_copy.remove((1, \"a\"))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tseen_copy.add((100 + i, \"g\"))\n"
    "\tEND\n"
    "\tprint(len(seen_copy) + len(seen))\n"
    "\tprint(seen_copy.contains((2, \"b\")))\n"
    "\tprint(seen_copy.contains((1, \"a\")))\n"
    "\tprint(cycle_total())\n"
    "END FUNCTION main\n";

static const char *behavior_source_joined(void) {
    static char buffer[8192];
    snprintf(buffer, sizeof buffer, "%s%s",
             behavior_source_head, behavior_source_tail);
    return buffer;
}

static const char *behavior_expected =
    "154\n3051\n87\n37\n1083\n45\ntrue\nfalse\n4\n";

static const char *behavior2_source_head =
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
    "PRIVATE FUNCTION fallback() RETURNS IMMUTABLE VALUE Cell:\n"
    "\tRETURN NEW Cell(x: -1, span: Wrap::Empty, label: \"n\")\n"
    "END FUNCTION fallback\n"
    "\n";

static const char *behavior2_source_tail =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE keyed: Map OF (Wrap, integer) TO Cell = Map OF (Wrap, integer) TO Cell {}\n"
    "\tkeyed.insert((Wrap::Span(0..3), 1), NEW Cell(x: 10, span: Wrap::Span(0..1), label: \"a\"))\n"
    "\tkeyed.insert((Wrap::Nested(Wrap::Span(0..2)), 2), NEW Cell(x: 20, span: Wrap::Empty, label: \"b\"))\n"
    "\tMUTABLE VALUE VARIABLE keyed_copy: Map OF (Wrap, integer) TO Cell = keyed.clone()\n"
    "\tkeyed_copy.remove((Wrap::Span(0..3), 1))\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "\t\tkeyed_copy.insert((Wrap::Span(i..i + 2), 100 + i), NEW Cell(x: i, span: Wrap::Empty, label: \"g\"))\n"
    "\tEND\n"
    "\tprint(len(keyed_copy) + keyed_copy.get((Wrap::Nested(Wrap::Span(0..2)), 2)).value_or(fallback()).x + len(keyed))\n"
    "\tMUTABLE VALUE VARIABLE nested: Map OF ((integer, integer), string) TO integer = Map OF ((integer, integer), string) TO integer {}\n"
    "\tnested.insert(((1, 2), \"a\"), 10)\n"
    "\tnested.insert(((3, 4), \"b\"), 20)\n"
    "\tMUTABLE VALUE VARIABLE nested_copy: Map OF ((integer, integer), string) TO integer = nested.clone()\n"
    "\tnested_copy.insert(((1, 2), \"a\"), 11)\n"
    "\tprint(len(nested_copy) + nested_copy.get(((1, 2), \"a\")).value_or(0) + nested.get(((1, 2), \"a\")).value_or(0) + nested_copy.get(((3, 4), \"b\")).value_or(0))\n"
    "\tMUTABLE VALUE VARIABLE sparse: Map OF (integer, string) TO Cell = Map OF (integer, string) TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..64:\n"
    "\t\tsparse.insert((i, \"s\"), NEW Cell(x: i, span: Wrap::Span(i..i + 2), label: \"s\"))\n"
    "\tEND\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..60:\n"
    "\t\tsparse.remove((i, \"s\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE sparse_copy: Map OF (integer, string) TO Cell = sparse.clone()\n"
    "\tsparse_copy.insert((500, \"z\"), NEW Cell(x: 500, span: Wrap::Empty, label: \"z\"))\n"
    "\tprint(len(sparse_copy) + sparse_copy.get((63, \"s\")).value_or(fallback()).x + show(sparse_copy.get((63, \"s\")).value_or(fallback()).span) + len(sparse))\n"
    "\tMUTABLE VALUE VARIABLE cleared: Map OF (integer, string) TO Cell = sparse.clone()\n"
    "\tcleared.clear()\n"
    "\tcleared.insert((7, \"c\"), NEW Cell(x: 7, span: Wrap::Nested(Wrap::Span(0..7)), label: \"c\"))\n"
    "\tprint(len(cleared) + cleared.get((7, \"c\")).value_or(fallback()).x + show(cleared.get((7, \"c\")).value_or(fallback()).span))\n"
    "\tMUTABLE VALUE VARIABLE empty: Map OF (integer, string) TO Cell = Map OF (integer, string) TO Cell {}\n"
    "\tMUTABLE VALUE VARIABLE empty_copy: Map OF (integer, string) TO Cell = empty.clone()\n"
    "\tempty_copy.insert((1, \"e\"), NEW Cell(x: 3, span: Wrap::Empty, label: \"e\"))\n"
    "\tMUTABLE VALUE VARIABLE single: Map OF (integer, string) TO Cell = Map OF (integer, string) TO Cell {}\n"
    "\tsingle.insert((1, \"o\"), NEW Cell(x: 4, span: Wrap::Span(0..4), label: \"o\"))\n"
    "\tMUTABLE VALUE VARIABLE single_copy: Map OF (integer, string) TO Cell = single.clone()\n"
    "\tprint(len(empty) + len(empty_copy) + single_copy.get((1, \"o\")).value_or(fallback()).x + show(single_copy.get((1, \"o\")).value_or(fallback()).span))\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF (integer, string) TO Cell = Map OF (integer, string) TO Cell {}\n"
    "\ttable.insert((1, \"a\"), NEW Cell(x: 10, span: Wrap::Span(0..3), label: \"a\"))\n"
    "\ttable.insert((2, \"b\"), NEW Cell(x: 20, span: Wrap::Span(0..4), label: \"b\"))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF (integer, string) TO Cell = table.clone()\n"
    "\tMUTABLE VALUE VARIABLE values: ARRAY OF Cell = copy.values()\n"
    "\tBIND 33 TO values AT 1.x\n"
    "\tprint((values AT 1).x + copy.get((2, \"b\")).value_or(fallback()).x + table.get((2, \"b\")).value_or(fallback()).x)\n"
    "\tMUTABLE VALUE VARIABLE keys: ARRAY OF (integer, string) = copy.keys()\n"
    "\tprint(len(keys) + (keys AT 0).0 + (keys AT 1).0)\n"
    "\tMUTABLE VALUE VARIABLE entries_total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE entry: ((integer, string), Cell) IN table.entries():\n"
    "\t\tBIND entries_total + entry.0.0 + entry.1.x TO entries_total\n"
    "\tEND\n"
    "\tprint(entries_total)\n"
    "\tMUTABLE VALUE VARIABLE pressure: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..4000:\n"
    "\t\tMUTABLE VALUE VARIABLE junk: Map OF (integer, string) TO Cell = table.clone()\n"
    "\t\tBIND pressure + len(junk) TO pressure\n"
    "\tEND\n"
    "\tprint(pressure)\n"
    "END FUNCTION main\n";

static const char *behavior2_source_joined(void) {
    static char buffer[8192];
    snprintf(buffer, sizeof buffer, "%s%s",
             behavior2_source_head, behavior2_source_tail);
    return buffer;
}

static const char *behavior2_expected =
    "63\n43\n74\n1015\n9\n73\n5\n33\n8000\n";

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
    "\tMUTABLE VALUE VARIABLE table: Map OF (integer, string) TO Cell = Map OF (integer, string) TO Cell {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\ttable.insert((i, \"k\"), NEW Cell(x: i, span: Wrap::Span(i..i + 3), label: \"c\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: Map OF (integer, string) TO Cell = table.clone()\n"
    "\t\tBIND total + len(copy) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static const char *value_loop_source =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE table: Map OF integer TO (integer, string) = Map OF integer TO (integer, string) {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\ttable.insert(i, (i, \"k\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF (integer, string) = Set OF (integer, string) {}\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "\t\tseen.add((i, \"k\"))\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "\t\tMUTABLE VALUE VARIABLE copy: Map OF integer TO (integer, string) = table.clone()\n"
    "\t\tMUTABLE VALUE VARIABLE seen_copy: Set OF (integer, string) = seen.clone()\n"
    "\t\tBIND total + len(copy) + len(seen_copy) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

void test_regression_305_tuple_key_clone_slab(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source_joined(), jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        behavior = run_source_options(behavior2_source_joined(),
                                      jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior2_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 clones of a sixteen-entry tuple-key map
       with structure values: the shell and its two
       slabs per clone, where the unslabbed clone
       paid a field allocation behind every key on
       top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            clone_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("320000\n", loop.output);
        snprintf(message, sizeof message,
                 "tuple-key clone allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)80000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 clones each of a sixteen-entry
       tuple-value map and a sixteen-element tuple
       set: the shell and its slab per clone, where
       the unslabbed clones paid a field allocation
       behind every value and element. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            value_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("640000\n", loop.output);
        snprintf(message, sizeof message,
                 "tuple-value clone allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)100000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
