#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a spine copy landed only the first
   uniform structure field of a tuple array on a
   nested slab, so the second and third structure
   fields retained into a private field allocation
   per element, and a structure array, a collection
   clone, and a keys, values, or entries snapshot
   retained every uniform tuple or structure field
   the same way, although the outer values already
   land on one slab allocation however the copy is
   forced. Every uniform tuple or structure field
   position of a slabbed copy now lands on a fresh
   slab of its own, and every uniform field of
   those one level down: a tuple of three
   structures clones into the array, the tuple
   slab, and three structure slabs, a structure of
   two tuple and two structure fields into the
   array, its slab, and four nested slabs, and a
   map of such structures clones and snapshots
   into the shell or array, the entry or tuple
   slab, and one slab per uniform field position,
   however many elements the copy holds. The fields
   copy across level by level and retain depth
   first at each field's own turn, so the retain
   order is the bulk order, and every range or
   nested-enumeration field fuses its payload slot
   into its slab tail. Each slab is new storage,
   never the source storage, so a place write
   through the copy lands in the copy alone, the
   descriptors sit strided in the containing fields
   with the slabs following them, so growth,
   compaction, clear, and the shared conversion
   move or release descriptors alone and never
   repoint a field, and a value moved out by pop,
   remove, or a replacing insert keeps every slab
   it names alive through its own release, the
   last sibling pooling each. A mixed field, a
   single element, and a count past a slab distance
   bound keep the private retain for that field.
 *
 * The teeth are the allocation bounds over a clone
 * loop over a sixteen-element tuple array of three
 * structures, where each clone is the array and
 * its four slabs and the unslabbed copy paid a
 * field allocation behind the second and third
 * structure of every element on top of it, and
 * over structure-array clone, map clone, values,
 * entries, and nested-tuple keys loops, where each
 * copy is its shell or array and one slab per
 * uniform field position. Around them, exact
 * behavior on the VM and the JIT: place writes
 * through the second and third fields and through
 * every structure field, reverse, pop, insert, and
 * remove escapes read and written after further
 * growth, a reference alias written after growth,
 * shared conversion written apart from the source,
 * map remove escapes, values and entries snapshots
 * written apart from their map, nested tuple keys
 * hashed and compared after a clone, a sparse
 * tombstoned source cloned and snapshotted, clear
 * and reuse, empty and single copies, a cycle
 * through a shared map snapshotted and cloned, and
 * allocation pressure, all with no heap leak. */

static const char *behavior_source_head =
    "PRIVATE ENUMERATION Wrap:\n"
    "	Span(range)\n"
    "	Nested(Wrap)\n"
    "	Held(Cell)\n"
    "	Empty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "	PUBLIC MUTABLE VALUE FIELD x: integer\n"
    "	PUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "	PUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE STRUCTURE Duo:\n"
    "	PUBLIC MUTABLE VALUE FIELD a: (integer, integer, string)\n"
    "	PUBLIC MUTABLE VALUE FIELD b: (integer, integer, string)\n"
    "	PUBLIC MUTABLE VALUE FIELD c: Cell\n"
    "	PUBLIC MUTABLE VALUE FIELD d: Cell\n"
    "END STRUCTURE Duo\n"
    "\n"
    "PRIVATE STRUCTURE Node:\n"
    "	PUBLIC MUTABLE VALUE FIELD peer: SHARED Map OF integer TO Node\n"
    "	PUBLIC MUTABLE VALUE FIELD duo: Duo\n"
    "	PUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE w: Wrap) RETURNS IMMUTABLE VALUE integer:\n"
    "	RETURN MATCH w { CASE Wrap::Span(IMMUTABLE VALUE r) THEN len(r), CASE Wrap::Nested(IMMUTABLE VALUE n) THEN show(n) + 1000, CASE Wrap::Held(IMMUTABLE VALUE c) THEN c.x + 2000, CASE Wrap::Empty THEN -1 }\n"
    "END FUNCTION show\n"
    "\n"
    "PRIVATE FUNCTION cell(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Cell:\n"
    "	RETURN NEW Cell(x: x, span: Wrap::Span(0..3), label: \"c\")\n"
    "END FUNCTION cell\n"
    "\n"
    "PRIVATE FUNCTION duo(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Duo:\n"
    "	RETURN NEW Duo(a: (x, x + 1, \"a\"), b: (x + 2, x + 3, \"b\"), c: cell(x + 10), d: NEW Cell(x: x + 20, span: Wrap::Held(cell(x + 30)), label: \"d\"))\n"
    "END FUNCTION duo\n"
    "\n"
    "PRIVATE FUNCTION fallback() RETURNS IMMUTABLE VALUE Duo:\n"
    "	RETURN duo(-100)\n"
    "END FUNCTION fallback\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "	MUTABLE VALUE VARIABLE pairs: ARRAY OF (Cell, Cell, Cell) = ARRAY END\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..4:\n"
    "		pairs.push((cell(i), cell(i + 100), cell(i + 200)))\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE cloned: ARRAY OF (Cell, Cell, Cell) = pairs.clone()\n"
    "	BIND 901 TO cloned AT 1 .1.x\n"
    "	BIND 902 TO cloned AT 1 .2.x\n"
    "	print((cloned AT 1).0.x + (cloned AT 1).1.x + (cloned AT 1).2.x + (pairs AT 1).1.x + (pairs AT 1).2.x)\n"
    "	MUTABLE VALUE VARIABLE reversed: ARRAY OF (Cell, Cell, Cell) = pairs\n"
    "	reversed.reverse()\n"
    "	BIND 903 TO reversed AT 0 .2.x\n"
    "	print((reversed AT 0).0.x + (reversed AT 0).2.x + (pairs AT 3).2.x + len(reversed))\n"
    "	MUTABLE VALUE VARIABLE popped_copy: ARRAY OF (Cell, Cell, Cell) = pairs.clone()\n"
    "	MUTABLE VALUE VARIABLE popped: (Cell, Cell, Cell) = popped_copy.pop().value_or((cell(-1), cell(-2), cell(-3)))\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "		popped_copy.push((cell(i), cell(i + 1), cell(i + 2)))\n"
    "	END\n"
    "	BIND 904 TO popped.1.x\n"
    "	BIND 905 TO popped.2.x\n"
    "	print(popped.0.x + popped.1.x + popped.2.x + (popped_copy AT 0).1.x + len(popped_copy) + len(pairs))\n"
    "	MUTABLE VALUE VARIABLE inserted: ARRAY OF (Cell, Cell, Cell) = pairs\n"
    "	inserted.insert(1, (cell(9), cell(19), cell(29)))\n"
    "	BIND 906 TO inserted AT 2 .2.x\n"
    "	print(len(inserted) + (inserted AT 1).2.x + (inserted AT 2).2.x + (pairs AT 1).2.x)\n"
    "	MUTABLE VALUE VARIABLE removed: ARRAY OF (Cell, Cell, Cell) = pairs.clone()\n";

static const char *behavior_source_mid =
    "	MUTABLE VALUE VARIABLE taken: (Cell, Cell, Cell) = removed.remove(0).value_or((cell(-1), cell(-2), cell(-3)))\n"
    "	BIND 907 TO taken.2.x\n"
    "	print(taken.0.x + taken.2.x + len(removed) + (removed AT 0).2.x)\n"
    "	MUTABLE VALUE VARIABLE duos: ARRAY OF Duo = ARRAY END\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..4:\n"
    "		duos.push(duo(i * 10))\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE duo_clone: ARRAY OF Duo = duos.clone()\n"
    "	BIND 911 TO duo_clone AT 1 .a.0\n"
    "	BIND 912 TO duo_clone AT 1 .b.1\n"
    "	BIND 913 TO duo_clone AT 1 .c.x\n"
    "	BIND 914 TO duo_clone AT 1 .d.x\n"
    "	print((duo_clone AT 1).a.0 + (duo_clone AT 1).b.1 + (duo_clone AT 1).c.x + (duo_clone AT 1).d.x + show((duo_clone AT 1).d.span) + (duos AT 1).a.0 + (duos AT 1).d.x)\n"
    "	MUTABLE REFERENCE VARIABLE alias: Duo = duo_clone AT 2\n"
    "	BIND 915 TO alias.b.0\n"
    "	BIND 916 TO alias.d.x\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "		duo_clone.push(duo(i))\n"
    "	END\n"
    "	print(alias.b.0 + alias.d.x + (duo_clone AT 2).b.0 + (duos AT 2).b.0 + len(duo_clone))\n"
    "	MUTABLE VALUE VARIABLE shared: SHARED ARRAY OF Duo = duos AS SHARED ARRAY OF Duo\n"
    "	MUTABLE VALUE VARIABLE shared_alias: SHARED ARRAY OF Duo = shared\n"
    "	shared_alias.push(duo(500))\n"
    "	BIND 917 TO shared_alias AT 0 .c.x\n"
    "	print((shared AT 0).c.x + len(shared) + (duos AT 0).c.x)\n"
    "	MUTABLE VALUE VARIABLE table: Map OF integer TO Duo = Map OF integer TO Duo {}\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..4:\n"
    "		table.insert(i, duo(i * 10))\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE map_clone: Map OF integer TO Duo = table.clone()\n"
    "	MUTABLE VALUE VARIABLE escaped: Duo = map_clone.remove(1).value_or(fallback())\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "		map_clone.insert(100 + i, duo(i))\n"
    "	END\n"
    "	BIND 921 TO escaped.a.0\n"
    "	BIND 922 TO escaped.d.x\n"
    "	print(escaped.a.0 + escaped.d.x + len(map_clone) + table.get(1).value_or(fallback()).a.0)\n"
    "	MUTABLE VALUE VARIABLE values: ARRAY OF Duo = table.values()\n"
    "	BIND 923 TO values AT 2 .b.0\n"
    "	BIND 924 TO values AT 2 .d.x\n"
    "	print((values AT 2).b.0 + (values AT 2).d.x + table.get(2).value_or(fallback()).b.0 + len(values))\n"
    "	MUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Duo) = table.entries()\n"
    "	MUTABLE VALUE VARIABLE entry_copy: ARRAY OF (integer, Duo) = entries.clone()\n"
    "	BIND 925 TO entry_copy AT 3 .1.a.1\n"
    "	BIND 926 TO entry_copy AT 3 .1.d.x\n"
    "	print((entry_copy AT 3).0 + (entry_copy AT 3).1.a.1 + (entry_copy AT 3).1.d.x + (entries AT 3).1.a.1 + table.get(3).value_or(fallback()).d.x)\n"
    "	MUTABLE VALUE VARIABLE entry_pop: (integer, Duo) = entry_copy.pop().value_or((0, fallback()))\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..40:\n"
    "		entry_copy.push((200 + i, duo(i)))\n"
    "	END\n"
    "	BIND 927 TO entry_pop.1.c.x\n"
    "	print(entry_pop.0 + entry_pop.1.c.x + len(entry_copy) + len(entries))\n"
    "	MUTABLE VALUE VARIABLE keyed: Map OF ((integer, string), (integer, range)) TO integer = Map OF ((integer, string), (integer, range)) TO integer {}\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..4:\n"
    "		keyed.insert(((i, \"k\"), (i + 100, 0..3)), i * 7)\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE keys: ARRAY OF ((integer, string), (integer, range)) = keyed.keys()\n"
    "	BIND 931 TO keys AT 1 .1.0\n";

static const char *behavior_source_tail =
    "	print(len(keys) + (keys AT 1).0.0 + (keys AT 1).1.0 + keyed.get(((1, \"k\"), (101, 0..3))).value_or(-1))\n"
    "	MUTABLE VALUE VARIABLE keyed_clone: Map OF ((integer, string), (integer, range)) TO integer = keyed.clone()\n"
    "	keyed_clone.insert(((50, \"k\"), (150, 0..3)), 999)\n"
    "	print(len(keyed_clone) + len(keyed) + keyed_clone.get(((2, \"k\"), (102, 0..3))).value_or(-1) + keyed.get(((50, \"k\"), (150, 0..3))).value_or(-1))\n"
    "	MUTABLE VALUE VARIABLE sparse: Map OF integer TO Duo = Map OF integer TO Duo {}\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..64:\n"
    "		sparse.insert(i, duo(i))\n"
    "	END\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..60:\n"
    "		sparse.remove(i)\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE sparse_clone: Map OF integer TO Duo = sparse.clone()\n"
    "	MUTABLE VALUE VARIABLE sparse_values: ARRAY OF Duo = sparse.values()\n"
    "	MUTABLE VALUE VARIABLE sparse_entries: ARRAY OF (integer, Duo) = sparse.entries()\n"
    "	BIND 941 TO sparse_values AT 0 .d.x\n"
    "	BIND 942 TO sparse_entries AT 1 .1.c.x\n"
    "	print(len(sparse_clone) + sparse_clone.get(63).value_or(fallback()).a.0 + (sparse_values AT 0).d.x + (sparse_entries AT 1).0 + (sparse_entries AT 1).1.c.x + sparse.get(60).value_or(fallback()).d.x)\n"
    "	MUTABLE VALUE VARIABLE empty: ARRAY OF Duo = ARRAY END\n"
    "	MUTABLE VALUE VARIABLE empty_copy: ARRAY OF Duo = empty.clone()\n"
    "	empty_copy.push(duo(7))\n"
    "	MUTABLE VALUE VARIABLE single: ARRAY OF Duo = ARRAY duo(8) END\n"
    "	MUTABLE VALUE VARIABLE single_copy: ARRAY OF Duo = single.clone()\n"
    "	BIND 961 TO single_copy AT 0 .d.x\n"
    "	print(len(empty) + len(empty_copy) + (empty_copy AT 0).a.0 + (single_copy AT 0).d.x + (single AT 0).d.x)\n"
    "	MUTABLE VALUE VARIABLE cleared: Map OF integer TO Duo = table.clone()\n"
    "	cleared.clear()\n"
    "	cleared.insert(7, duo(70))\n"
    "	print(len(cleared) + cleared.get(7).value_or(fallback()).d.x + len(table))\n"
    "	MUTABLE VALUE VARIABLE shared_map: SHARED Map OF integer TO Node = Map OF integer TO Node {} AS SHARED Map OF integer TO Node\n"
    "	MUTABLE VALUE VARIABLE map_alias: SHARED Map OF integer TO Node = shared_map\n"
    "	map_alias.insert(1, NEW Node(peer: shared_map, duo: duo(10), value: 1))\n"
    "	map_alias.insert(2, NEW Node(peer: shared_map, duo: duo(20), value: 2))\n"
    "	MUTABLE VALUE VARIABLE cycle_entries: ARRAY OF (integer, Node) = shared_map.entries()\n"
    "	MUTABLE VALUE VARIABLE cycle_copy: ARRAY OF (integer, Node) = cycle_entries.clone()\n"
    "	print(len(cycle_copy) + (cycle_copy AT 1).0 + (cycle_copy AT 1).1.value + (cycle_copy AT 1).1.duo.d.x)\n"
    "	MUTABLE VALUE VARIABLE pressure: integer = 0\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..4000:\n"
    "		MUTABLE VALUE VARIABLE junk: ARRAY OF Duo = duos.clone()\n"
    "		BIND pressure + len(junk) TO pressure\n"
    "	END\n"
    "	print(pressure)\n"
    "END FUNCTION main\n";

static const char *behavior_source_joined(void) {
    static char buffer[16384];
    snprintf(buffer, sizeof buffer, "%s%s%s",
             behavior_source_head, behavior_source_mid,
             behavior_source_tail);
    return buffer;
}

static const char *behavior_expected =
    "2106\n"
    "1113\n"
    "1959\n"
    "1141\n"
    "1111\n"
    "5730\n"
    "2812\n"
    "932\n"
    "1896\n"
    "1873\n"
    "1935\n"
    "977\n"
    "943\n"
    "22\n"
    "2091\n"
    "997\n"
    "95\n"
    "46\n"
    "16000\n";

static const char *pairs_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "	Span(range)\n"
    "	Nested(Wrap)\n"
    "	Held(Cell)\n"
    "	Empty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "	PUBLIC MUTABLE VALUE FIELD x: integer\n"
    "	PUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "	PUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE STRUCTURE Duo:\n"
    "	PUBLIC MUTABLE VALUE FIELD a: (integer, integer, string)\n"
    "	PUBLIC MUTABLE VALUE FIELD b: (integer, integer, string)\n"
    "	PUBLIC MUTABLE VALUE FIELD c: Cell\n"
    "	PUBLIC MUTABLE VALUE FIELD d: Cell\n"
    "END STRUCTURE Duo\n"
    "\n"
    "PRIVATE FUNCTION cell(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Cell:\n"
    "	RETURN NEW Cell(x: x, span: Wrap::Span(0..3), label: \"c\")\n"
    "END FUNCTION cell\n"
    "\n"
    "PRIVATE FUNCTION duo(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Duo:\n"
    "	RETURN NEW Duo(a: (x, x + 1, \"a\"), b: (x + 2, x + 3, \"b\"), c: cell(x + 10), d: cell(x + 20))\n"
    "END FUNCTION duo\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "	MUTABLE VALUE VARIABLE pairs: ARRAY OF (Cell, Cell, Cell) = ARRAY END\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "		pairs.push((cell(i), cell(i + 100), cell(i + 200)))\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE total: integer = 0\n"
    "	FOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "		MUTABLE VALUE VARIABLE copy: ARRAY OF (Cell, Cell, Cell) = pairs.clone()\n"
    "		BIND total + (copy AT 3).2.x TO total\n"
    "	END\n"
    "	print(total)\n"
    "END FUNCTION main\n";

static const char *duo_loop_source =
    "PRIVATE ENUMERATION Wrap:\n"
    "	Span(range)\n"
    "	Nested(Wrap)\n"
    "	Held(Cell)\n"
    "	Empty\n"
    "END ENUMERATION Wrap\n"
    "\n"
    "PRIVATE STRUCTURE Cell:\n"
    "	PUBLIC MUTABLE VALUE FIELD x: integer\n"
    "	PUBLIC MUTABLE VALUE FIELD span: Wrap\n"
    "	PUBLIC MUTABLE VALUE FIELD label: string\n"
    "END STRUCTURE Cell\n"
    "\n"
    "PRIVATE STRUCTURE Duo:\n"
    "	PUBLIC MUTABLE VALUE FIELD a: (integer, integer, string)\n"
    "	PUBLIC MUTABLE VALUE FIELD b: (integer, integer, string)\n"
    "	PUBLIC MUTABLE VALUE FIELD c: Cell\n"
    "	PUBLIC MUTABLE VALUE FIELD d: Cell\n"
    "END STRUCTURE Duo\n"
    "\n"
    "PRIVATE FUNCTION cell(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Cell:\n"
    "	RETURN NEW Cell(x: x, span: Wrap::Span(0..3), label: \"c\")\n"
    "END FUNCTION cell\n"
    "\n"
    "PRIVATE FUNCTION duo(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Duo:\n"
    "	RETURN NEW Duo(a: (x, x + 1, \"a\"), b: (x + 2, x + 3, \"b\"), c: cell(x + 10), d: cell(x + 20))\n"
    "END FUNCTION duo\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "	MUTABLE VALUE VARIABLE duos: ARRAY OF Duo = ARRAY END\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "		duos.push(duo(i))\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE table: Map OF integer TO Duo = Map OF integer TO Duo {}\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "		table.insert(i, duo(i))\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE keyed: Map OF ((integer, string), (integer, range)) TO integer = Map OF ((integer, string), (integer, range)) TO integer {}\n"
    "	FOR IMMUTABLE VALUE i: integer IN 0..16:\n"
    "		keyed.insert(((i, \"k\"), (i + 100, 0..3)), i)\n"
    "	END\n"
    "	MUTABLE VALUE VARIABLE total: integer = 0\n"
    "	FOR IMMUTABLE VALUE round: integer IN 0..20000:\n"
    "		MUTABLE VALUE VARIABLE copy: ARRAY OF Duo = duos.clone()\n"
    "		MUTABLE VALUE VARIABLE map_copy: Map OF integer TO Duo = table.clone()\n"
    "		MUTABLE VALUE VARIABLE values: ARRAY OF Duo = table.values()\n"
    "		MUTABLE VALUE VARIABLE entries: ARRAY OF (integer, Duo) = table.entries()\n"
    "		MUTABLE VALUE VARIABLE keys: ARRAY OF ((integer, string), (integer, range)) = keyed.keys()\n"
    "		BIND total + (copy AT 3).d.x + len(map_copy) + (values AT 3).b.0 + (entries AT 3).1.c.x + (keys AT 3).1.0 TO total\n"
    "	END\n"
    "	print(total)\n"
    "END FUNCTION main\n";


void test_regression_307_nested_field_slab(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source_joined(), jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 clones of a sixteen-element tuple array
       of three structures: the array, the tuple
       slab, and three structure slabs per clone,
       where the copy that slabbed the first field
       alone paid a field allocation behind the
       second and third structure of every element
       on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            pairs_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("4060000\n", loop.output);
        snprintf(message, sizeof message,
                 "tuple array clone allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)120000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* 20000 rounds of a structure-array clone, a map
       clone, a values snapshot, and an entries
       snapshot over sixteen structures of two tuple
       and two structure fields, and a keys snapshot
       over sixteen nested tuple keys: each copy its
       shell or array and one slab per uniform field
       position, where the unslabbed fields paid a
       field allocation behind every field of every
       element on top of it. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            duo_loop_source, jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("3200000\n", loop.output);
        snprintf(message, sizeof message,
                 "nested field copies allocated %zu objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)620000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
