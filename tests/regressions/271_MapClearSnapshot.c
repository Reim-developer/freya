#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: the entries snapshot lifecycle paid per
   field and per tuple past the slab itself. Cloning an
   entries array retained every tuple into a private
   field allocation - 65 heap objects for 64 entries -
   the snapshot, clone, and keys paths retained slot by
   slot through the general retain, teardown walked a
   worklist frame per tuple, and a string candidate
   under 4 bytes fell back to the JIT helper for the
   whole map or set operation. A tuple array now clones
   onto a fresh slab of its own, two heap objects
   however many tuples it holds, with the fields copied
   in bulk and retained in place; the snapshot and clone
   spines copy their slots in bulk and retain in place
   in the same order; a bare array, map, or set of bulk
   leaves or tuples of them tears down in one reverse
   pass, dropping a shared slab count once; clear skips
   the release call for slots that own nothing; and the
   JIT probe compares a short candidate by byte loads
   on x86-64 and ARM64, every byte, no load leaving the
   string.
 *
 * The teeth are the allocation bound over a clone loop
 * on a 64-entry entries snapshot, which the per-tuple
 * copies break by a factor of 32, and the JIT helper
 * bound over a hot short-key loop with distinct cached
 * keys, which the per-operation helper breaks by seven
 * calls per round. Around them, exact behavior on the
 * VM and the JIT: empty, one, two, and three byte keys
 * through get, insert, remove, and set operations, a
 * cloned snapshot mutated through its tuple fields
 * while the source keeps its own, a popped tuple
 * outliving its clone, a replaced and a duplicated
 * tuple in a slab array, a comparator sort of a clone,
 * wide structure, nested map, and SHARED values through
 * a clone, tombstoned snapshots, clear on a clone, in
 * place, through a copy-on-write alias, and through a
 * SHARED alias, and a cycle closing through a cloned
 * slab tuple, collected with no leak. */

static const char *behavior_source_a =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "	MUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
    "	IMMUTABLE VALUE VARIABLE empty: string = \" \".trim()\n"
    "	IMMUTABLE VALUE VARIABLE empty2: string = \"  \".trim()\n"
    "	m.insert(empty, 0)\n"
    "	m.insert(\"a\", 1)\n"
    "	m.insert(\"ab\", 2)\n"
    "	m.insert(\"abc\", 3)\n"
    "	IMMUTABLE VALUE VARIABLE key_a: string = \"a\" + \"b\"\n"
    "	IMMUTABLE VALUE VARIABLE key_abc: string = \"ab\" + \"c\"\n"
    "	IMMUTABLE VALUE VARIABLE key_1: string = \"a\" + \"c\"\n"
    "	print(m.get(empty2).value_or(-1))\n"
    "	print(m.get(key_a).value_or(-1))\n"
    "	print(m.get(key_abc).value_or(-1))\n"
    "	print(m.get(key_1).value_or(-1))\n"
    "	print(m.contains(key_a))\n"
    "	print(m.insert(key_a, 22).value_or(-1))\n"
    "	print(m.get(key_a).value_or(-1))\n"
    "	print(m.remove(key_abc).value_or(-1))\n"
    "	print(m.contains(key_abc))\n"
    "	m.insert(key_abc, 33)\n"
    "	print(m.get(key_abc).value_or(-1))\n"
    "	print(len(m))\n"
    "\n"
    "	MUTABLE VALUE VARIABLE seen: Set OF string = Set OF string {}\n"
    "	print(seen.add(key_a))\n"
    "	print(seen.add(key_a))\n"
    "	print(seen.contains(key_abc))\n"
    "	print(seen.remove(key_a))\n"
    "	print(seen.contains(key_a))\n"
    "	print(len(seen))\n"
    "\n"
    "	MUTABLE VALUE VARIABLE es: ARRAY OF (string, integer) = Map OF string TO integer { \"b\": 2, \"a\": 1, \"c\": 3 }.entries()\n"
    "	MUTABLE VALUE VARIABLE cloned: ARRAY OF (string, integer) = es.clone()\n"
    "	BIND 99 TO (cloned AT 0).1\n"
    "	BIND \"zz\" TO (cloned AT 1).0\n"
    "	print((es AT 0).0)\n"
    "	print((es AT 0).1)\n"
    "	print((es AT 1).0)\n"
    "	print((cloned AT 0).1)\n"
    "	print((cloned AT 1).0)\n"
    "	IMMUTABLE VALUE VARIABLE popped: (string, integer) = cloned.pop().value_or((\"none\", -1))\n"
    "	BIND ARRAY END TO cloned\n"
    "	print(popped.0)\n"
    "	print(popped.1)\n"
    "	print(len(es))\n"
    "\n"
    "	MUTABLE VALUE VARIABLE replaced: ARRAY OF (string, integer) = es.clone()\n"
    "	BIND (\"new\", 9) TO replaced AT 0\n"
    "	replaced.push(replaced AT 1)\n"
    "	print(len(replaced))\n"
    "	print((replaced AT 0).0)\n"
    "	print((replaced AT 3).0)\n"
    "	print((replaced AT 3).1)\n"
    "	BIND ARRAY END TO replaced\n"
    "	print((es AT 0).1)\n"
    "\n"
    "	MUTABLE VALUE VARIABLE sorted: ARRAY OF (string, integer) = es.clone()\n"
    "	sorted.sort(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: (string, integer), IMMUTABLE VALUE y: (string, integer)) RETURNS IMMUTABLE VALUE integer THEN y.1 - x.1)\n"
    "	print((sorted AT 0).0)\n"
    "	print((es AT 0).0)\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected_a =
    "0\n"
    "2\n"
    "3\n"
    "-1\n"
    "true\n"
    "2\n"
    "22\n"
    "3\n"
    "false\n"
    "33\n"
    "4\n"
    "true\n"
    "false\n"
    "false\n"
    "true\n"
    "false\n"
    "0\n"
    "b\n"
    "2\n"
    "a\n"
    "99\n"
    "zz\n"
    "c\n"
    "3\n"
    "3\n"
    "4\n"
    "new\n"
    "a\n"
    "1\n"
    "2\n"
    "c\n"
    "b\n"
    ;

static const char *behavior_source_b =
    "PRIVATE STRUCTURE Point:\n"
    "	PUBLIC MUTABLE VALUE FIELD x: integer\n"
    "	PUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE STRUCTURE Node:\n"
    "	PUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Holder\n"
    "	PUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "	PUBLIC MUTABLE VALUE FIELD entries: ARRAY OF (string, Node)\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "	MUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"ab\": 2 }\n"
    "	MUTABLE VALUE VARIABLE wide: Map OF string TO Point = Map OF string TO Point {}\n"
    "	wide.insert(\"p\", NEW Point(x: 3, y: 4))\n"
    "	wide.insert(\"q\", NEW Point(x: 5, y: 6))\n"
    "	MUTABLE VALUE VARIABLE points: ARRAY OF (string, Point) = wide.entries().clone()\n"
    "	BIND 70 TO (points AT 0).1.x\n"
    "	print((points AT 0).1.x)\n"
    "	print(wide.get(\"p\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\n"
    "	MUTABLE VALUE VARIABLE nested: Map OF string TO (Map OF string TO integer) = Map OF string TO (Map OF string TO integer) {}\n"
    "	nested.insert(\"inner\", Map OF string TO integer { \"x\": 7 })\n"
    "	MUTABLE VALUE VARIABLE inners: ARRAY OF (string, Map OF string TO integer) = nested.entries().clone()\n"
    "	(inners AT 0).1.insert(\"y\", 8)\n"
    "	print((inners AT 0).1.get(\"y\").value_or(-1))\n"
    "	print(nested.get(\"inner\").value_or(Map OF string TO integer {}).contains(\"y\"))\n"
    "\n"
    "	MUTABLE VALUE VARIABLE shared_values: Map OF string TO (SHARED ARRAY OF integer) = Map OF string TO (SHARED ARRAY OF integer) {}\n"
    "	MUTABLE VALUE VARIABLE shared_xs: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
    "	shared_values.insert(\"xs\", shared_xs)\n"
    "	MUTABLE VALUE VARIABLE shared_entries: ARRAY OF (string, SHARED ARRAY OF integer) = shared_values.entries().clone()\n"
    "	(shared_entries AT 0).1.push(3)\n"
    "	print(len(shared_xs))\n"
    "	print(shared_xs AT 2)\n"
    "\n"
    "	MUTABLE VALUE VARIABLE tomb: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "	MUTABLE VALUE VARIABLE i: integer = 0\n"
    "\n"
    "	WHILE i LESS THAN 64:\n"
    "		tomb.insert(i, i * 2)\n"
    "		BIND i + 1 TO i\n"
    "	END\n"
    "\n"
    "	BIND 0 TO i\n"
    "\n"
    "	WHILE i LESS THAN 64:\n"
    "		IF i % 2 EQUAL 0:\n"
    "			tomb.remove(i)\n"
    "		END\n"
    "		BIND i + 1 TO i\n"
    "	END\n"
    "\n"
    "	print(len(tomb.keys()))\n"
    "	print(tomb.keys() AT 0)\n"
    "	print(tomb.keys() AT 31)\n"
    "	print(tomb.values() AT 31)\n"
    "	print((tomb.entries().clone() AT 31).1)\n"
    "	MUTABLE VALUE VARIABLE tomb_clone: Map OF integer TO integer = tomb.clone()\n"
    "	tomb_clone.clear()\n"
    "	print(len(tomb_clone))\n"
    "	print(len(tomb))\n"
    "	tomb.clear()\n"
    "	print(len(tomb))\n"
    "	tomb.insert(5, 50)\n"
    "	print(tomb.get(5).value_or(-1))\n"
    "\n"
    "	MUTABLE VALUE VARIABLE alias: Map OF string TO integer = m\n"
    "	alias.clear()\n"
    "	print(len(alias))\n"
    "	print(len(m))\n"
    "	MUTABLE VALUE VARIABLE shared_map: SHARED Map OF string TO integer = (Map OF string TO integer { \"s\": 1 }).share()\n"
    "	MUTABLE VALUE VARIABLE shared_alias: SHARED Map OF string TO integer = shared_map\n"
    "	shared_alias.clear()\n"
    "	print(len(shared_map))\n"
    "\n"
    "	MUTABLE VALUE VARIABLE nodes: Map OF string TO Node = Map OF string TO Node {}\n"
    "	MUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Holder = ARRAY END AS SHARED ARRAY OF Holder\n"
    "	nodes.insert(\"n\", NEW Node(items: cycle_xs, value: 42))\n"
    "	IMMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(entries: nodes.entries().clone())\n"
    "	cycle_xs.push(holder)\n"
    "	print(((cycle_xs AT 0).entries AT 0).1.value)\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected_b =
    "70\n"
    "3\n"
    "8\n"
    "false\n"
    "3\n"
    "3\n"
    "32\n"
    "1\n"
    "63\n"
    "126\n"
    "126\n"
    "0\n"
    "32\n"
    "0\n"
    "50\n"
    "0\n"
    "1\n"
    "0\n"
    "42\n"
    ;

void test_regression_271_map_clear_snapshot(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        const char *sources[2] = {behavior_source_a,
                                  behavior_source_b};
        const char *expected[2] = {behavior_expected_a,
                                   behavior_expected_b};
        size_t part;
        for (part = 0; part < 2; part++) {
            RunResult behavior = run_source_options(
                sources[part], jit_enabled, 1);
            TEST_ASSERT_EQUAL_INT_MESSAGE(
                0, behavior.status, behavior.diagnostics);
            TEST_ASSERT_EQUAL_STRING(expected[part],
                                     behavior.output);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(
                baseline, freya_runtime_live_objects(),
                "heap objects leaked");
        }
    }

    /* The allocation bound: 2000 clones of a 64-entry
       entries snapshot allocate the array and the slab
       per iteration, where a private field allocation
       per tuple allocated 65 heap objects per
       iteration. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t allocations_before =
            freya_runtime_total_allocations();
        RunResult loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 64:\n"
            "\t\tm.insert(\"key{i}\", i)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tIMMUTABLE VALUE VARIABLE es: ARRAY OF "
            "(string, integer) = m.entries()\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 2000:\n"
            "\t\tIMMUTABLE VALUE VARIABLE cloned: ARRAY OF "
            "(string, integer) = es.clone()\n"
            "\t\tBIND total + len(cloned) + "
            "(cloned AT 0).1 + (cloned AT 63).1 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t allocations =
            freya_runtime_total_allocations() -
            allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("254000\n", loop.output);
        snprintf(message, sizeof message,
                 "entries clone loop allocated %zu heap "
                 "objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)7000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The helper bound: 20000 iterations of short-key
       map and set operations through distinct cached
       keys compare the candidate by byte loads inline,
       so the helpers stay near the baseline loop where
       the per-operation helper alone added seven calls
       per round. */
    {
        char message[160];
        RunResult baseline_loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult hot = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE seen: Set OF string = "
            "Set OF string {}\n"
            "\tIMMUTABLE VALUE VARIABLE key_ab: string = "
            "\"a\" + \"b\"\n"
            "\tIMMUTABLE VALUE VARIABLE key_cd: string = "
            "\"c\" + \"d\"\n"
            "\tIMMUTABLE VALUE VARIABLE key_cd2: string = "
            "\"c\" + \"d\"\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tm.insert(\"ab\", 1)\n"
            "\tseen.add(\"ab\")\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tm.insert(key_ab, i)\n"
            "\t\tm.insert(key_cd, i)\n"
            "\t\tBIND total + m.get(key_ab).value_or(0) % 7 "
            "TO total\n"
            "\t\tIF m.contains(key_cd2):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND total + m.get_or(key_ab, 0) % 7 TO "
            "total\n"
            "\t\tIF seen.add(key_cd2):\n"
            "\t\t\tBIND total + 100 TO total\n"
            "\t\tEND\n"
            "\t\tIF seen.contains(key_ab):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND total + m.remove(key_cd2).value_or(0) "
            "% 7 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(len(m))\n"
            "\tprint(len(seen))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, baseline_loop.status,
            baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        snprintf(message, sizeof message,
                 "hot short-key loop added %zu JIT helpers "
                 "over the baseline loop",
                 hot.stats.jit_helper_calls -
                     baseline_loop.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            hot.stats.jit_helper_calls <=
                baseline_loop.stats.jit_helper_calls +
                    (size_t)2000,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
