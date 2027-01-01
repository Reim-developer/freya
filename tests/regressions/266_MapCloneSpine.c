#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: cloning a collection spine re-inserted every
   entry, paying a hash, a probe walk, and an equality check
   per entry to rediscover keys the source already proved
   unique, and the clone was sized exactly to the source
   count, so the mutation the clone exists to absorb - the
   copy-on-write insert, the first insert through a SHARED
   alias - immediately grew it through a second allocation
   and a copy of both regions. The clone now copies the
   dense entries in bulk in insertion order, takes its
   bucket region verbatim or rebuilt from the source packed
   hash bits, and carries one entry of headroom, so that
   first insert lands in place. The source compacts first,
   as at the dense-entries boundary, so tombstones drop out
   of the copy and no alias observes a difference.
 *
 * The teeth are the probe and allocation bounds over a
   copy-on-write insert loop on a 64-entry map: re-inserting
   the clone and growing it on the insert examined well
   over a hundred bucket slots and allocated twice per
   iteration, where the bulk clone examines only the insert
   probe and allocates once. A share loop carries the same
   probe bound. Around them, exact behavior on the VM and
   the JIT: copy-on-write insert, replace, and remove
   isolation, clone and share in both directions, a
   tombstoned source cloned and then mutated itself, set
   copy-on-write and share, the bucket-count boundaries a
   one-entry reserve crosses, wide tuple and structure
   values, a nested map value, a backed 200-entry map, a
   SHARED element still aliasing through the clone, a
   drained source whose bucket region dwarfs its live
   count, and a
   copy-on-write clone inside a sort comparator while a
   sort guard is active.
 */

static const char *behavior_source_a =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"b\": 2, \"a\": 1, \"c\": 3 }\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF string TO integer = m\n"
    "\tcopy.insert(\"d\", 4)\n"
    "\tcopy.insert(\"a\", 10)\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\tprint(copy.keys().join(\"|\"))\n"
    "\tprint(m.get(\"a\").value_or(-1))\n"
    "\tprint(copy.get(\"a\").value_or(-1))\n"
    "\tcopy.remove(\"b\")\n"
    "\tprint(copy.keys().join(\"|\"))\n"
    "\tprint(len(m))\n"
    "\tIMMUTABLE VALUE VARIABLE cloned: Map OF string TO integer = m.clone()\n"
    "\tprint(cloned.keys().join(\"|\"))\n"
    "\tIMMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO integer = m.share()\n"
    "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO integer = shared\n"
    "\talias.insert(\"s\", 7)\n"
    "\tprint(shared.get(\"s\").value_or(-1))\n"
    "\tprint(len(m))\n"
    "\tMUTABLE VALUE VARIABLE bare: Map OF string TO integer = shared.clone()\n"
    "\tbare.insert(\"t\", 8)\n"
    "\tprint(len(shared))\n"
    "\tprint(bare.get(\"t\").value_or(-1))\n"
    "\tMUTABLE VALUE VARIABLE tomb: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 128:\n"
    "\t\ttomb.insert(i, i * 3)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 128:\n"
    "\t\tIF i % 2 EQUAL 0:\n"
    "\t\t\ttomb.remove(i)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE tomb_copy: Map OF integer TO integer = tomb\n"
    "\ttomb_copy.insert(1000, 9)\n"
    "\tprint(len(tomb))\n"
    "\tprint(len(tomb_copy))\n"
    "\tprint(tomb.keys() AT 0)\n"
    "\tprint(tomb.keys() AT 63)\n"
    "\tprint(tomb_copy.keys() AT 64)\n"
    "\tprint(tomb.get(127).value_or(-1))\n"
    "\ttomb.insert(2000, 11)\n"
    "\tprint(len(tomb_copy))\n"
    "\tprint(tomb.get(2000).value_or(-1))\n"
    "\ttomb.remove(1)\n"
    "\tprint(len(tomb))\n"
    "\tprint(tomb.contains(1))\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF string = Set OF string { \"one\", \"two\", \"three\" }\n"
    "\tMUTABLE VALUE VARIABLE seen_copy: Set OF string = seen\n"
    "\tseen_copy.add(\"four\")\n"
    "\tseen_copy.remove(\"one\")\n"
    "\tprint(seen.elements().join(\"|\"))\n"
    "\tprint(seen_copy.elements().join(\"|\"))\n"
    "\tIMMUTABLE VALUE VARIABLE seen_shared: SHARED Set OF string = seen.share()\n"
    "\tseen_shared.add(\"five\")\n"
    "\tprint(len(seen))\n"
    "\tprint(seen_shared.contains(\"five\"))\n"
    "\tMUTABLE VALUE VARIABLE sizes: ARRAY OF integer = ARRAY 0, 1, 5, 11, 22, 45, 64 END\n"
    "\tFOR IMMUTABLE VALUE size: integer IN sizes:\n"
    "\t\tMUTABLE VALUE VARIABLE sized: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "\t\tBIND 0 TO i\n"
    "\t\tWHILE i LESS THAN size:\n"
    "\t\t\tsized.insert(i, i + 100)\n"
    "\t\t\tBIND i + 1 TO i\n"
    "\t\tEND\n"
    "\t\tMUTABLE VALUE VARIABLE sized_copy: Map OF integer TO integer = sized\n"
    "\t\tsized_copy.insert(10000, 1)\n"
    "\t\tprint(len(sized))\n"
    "\t\tprint(len(sized_copy))\n"
    "\t\tprint(sized_copy.get(10000).value_or(-1))\n"
    "\t\tIF size GREATER THAN 0:\n"
    "\t\t\tprint(sized_copy.get(size - 1).value_or(-1))\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected_a =
    "b|a|c\n"
    "b|a|c|d\n"
    "1\n"
    "10\n"
    "a|c|d\n"
    "3\n"
    "b|a|c\n"
    "7\n"
    "3\n"
    "4\n"
    "8\n"
    "64\n"
    "65\n"
    "1\n"
    "127\n"
    "1000\n"
    "381\n"
    "65\n"
    "11\n"
    "64\n"
    "false\n"
    "one|two|three\n"
    "two|three|four\n"
    "3\n"
    "true\n"
    "0\n"
    "1\n"
    "1\n"
    "1\n"
    "2\n"
    "1\n"
    "100\n"
    "5\n"
    "6\n"
    "1\n"
    "104\n"
    "11\n"
    "12\n"
    "1\n"
    "110\n"
    "22\n"
    "23\n"
    "1\n"
    "121\n"
    "45\n"
    "46\n"
    "1\n"
    "144\n"
    "64\n"
    "65\n"
    "1\n"
    "163\n"
    ;

static const char *behavior_source_b =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE wide: Map OF integer TO (integer, string) = Map OF integer TO (integer, string) {}\n"
    "\twide.insert(1, (10, \"ten\"))\n"
    "\twide.insert(2, (20, \"twenty\"))\n"
    "\tMUTABLE VALUE VARIABLE wide_copy: Map OF integer TO (integer, string) = wide\n"
    "\twide_copy.insert(3, (30, \"thirty\"))\n"
    "\tprint(len(wide))\n"
    "\tprint((wide_copy.get(2).value_or((0, \"none\"))).0)\n"
    "\tprint((wide_copy.get(3).value_or((0, \"none\"))).1)\n"
    "\tMUTABLE VALUE VARIABLE points: Map OF string TO Point = Map OF string TO Point {}\n"
    "\tpoints.insert(\"p\", NEW Point(x: 3, y: 4))\n"
    "\tMUTABLE VALUE VARIABLE points_copy: Map OF string TO Point = points\n"
    "\tpoints_copy.insert(\"q\", NEW Point(x: 5, y: 6))\n"
    "\tprint(len(points))\n"
    "\tprint(points_copy.get(\"p\").value_or(NEW Point(x: 0, y: 0)).x)\n"
    "\tprint(points_copy.get(\"q\").value_or(NEW Point(x: 0, y: 0)).y)\n"
    "\tMUTABLE VALUE VARIABLE nested: Map OF string TO (Map OF string TO integer) = Map OF string TO (Map OF string TO integer) {}\n"
    "\tMUTABLE VALUE VARIABLE inner: Map OF string TO integer = Map OF string TO integer { \"x\": 1 }\n"
    "\tnested.insert(\"inner\", inner)\n"
    "\tMUTABLE VALUE VARIABLE nested_copy: Map OF string TO (Map OF string TO integer) = nested\n"
    "\tnested_copy.insert(\"other\", inner)\n"
    "\tprint(len(nested))\n"
    "\tprint(nested_copy.get(\"inner\").value_or(Map OF string TO integer {}).get(\"x\").value_or(-1))\n"
    "\tMUTABLE VALUE VARIABLE big: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 200:\n"
    "\t\tbig.insert(i, i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE big_copy: Map OF integer TO integer = big\n"
    "\tbig_copy.insert(200, 200)\n"
    "\tprint(len(big))\n"
    "\tprint(len(big_copy))\n"
    "\tprint(big_copy.keys() AT 0)\n"
    "\tprint(big_copy.keys() AT 200)\n"
    "\tMUTABLE VALUE VARIABLE shared_values: Map OF string TO (SHARED ARRAY OF integer) = Map OF string TO (SHARED ARRAY OF integer) {}\n"
    "\tMUTABLE VALUE VARIABLE shared_xs: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tshared_values.insert(\"xs\", shared_xs)\n"
    "\tMUTABLE VALUE VARIABLE shared_copy: Map OF string TO (SHARED ARRAY OF integer) = shared_values\n"
    "\tshared_copy.insert(\"ys\", shared_xs)\n"
    "\tIMMUTABLE VALUE VARIABLE got: SHARED ARRAY OF integer = shared_copy.get(\"xs\").value_or(ARRAY END AS SHARED ARRAY OF integer)\n"
    "\tgot.push(3)\n"
    "\tprint(len(shared_xs))\n"
    "\tprint(len(shared_values))\n"
    "\tprint(len(shared_copy))\n"
    "\tMUTABLE VALUE VARIABLE drained: Map OF integer TO integer = Map OF integer TO integer {}\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 2000:\n"
    "\t\tdrained.insert(i, i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tdrained.clear()\n"
    "\tdrained.insert(1, 10)\n"
    "\tdrained.insert(2, 20)\n"
    "\tMUTABLE VALUE VARIABLE drained_copy: Map OF integer TO integer = drained\n"
    "\tdrained_copy.insert(3, 30)\n"
    "\tprint(len(drained))\n"
    "\tprint(len(drained_copy))\n"
    "\tprint(drained_copy.get(1).value_or(-1))\n"
    "\tprint(drained_copy.get(3).value_or(-1))\n"
    "\tprint(drained_copy.keys() AT 2)\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 3, 1, 2 END\n"
    "\tMUTABLE VALUE VARIABLE guard: Map OF string TO integer = Map OF string TO integer { \"during\": 1 }\n"
    "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE guard, MUTABLE VALUE done (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tIF NOT done:\n"
    "\t\t\tBIND TRUE TO done\n"
    "\t\t\tMUTABLE VALUE VARIABLE guard_copy: Map OF string TO integer = guard\n"
    "\t\t\tguard_copy.insert(\"copy\", 2)\n"
    "\t\t\tprint(len(guard))\n"
    "\t\t\tprint(len(guard_copy))\n"
    "\t\tEND\n"
    "\t\tRETURN a - b\n"
    "\tEND)\n"
    "\tprint(xs AT 0)\n"
    "\tprint(xs AT 2)\n"
    "\tprint(len(guard))\n"
    "END FUNCTION main\n"
    ;

static const char *behavior_expected_b =
    "2\n"
    "20\n"
    "thirty\n"
    "1\n"
    "3\n"
    "6\n"
    "1\n"
    "1\n"
    "200\n"
    "201\n"
    "0\n"
    "200\n"
    "3\n"
    "1\n"
    "2\n"
    "2\n"
    "3\n"
    "10\n"
    "30\n"
    "3\n"
    "1\n"
    "2\n"
    "1\n"
    "3\n"
    "1\n"
    ;

void test_regression_266_map_clone_spine(void) {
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

    /* The copy-on-write bound: 2000 iterations aliasing a
       64-entry map and inserting one new key into the copy
       examine only the insert probe and allocate only the
       clone shell per iteration, where re-inserting the
       clone and growing it on the insert examined over a
       hundred bucket slots and allocated twice. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t probes_before = freya_vm_collection_probes();
        size_t allocations_before =
            freya_runtime_total_allocations();
        RunResult cow = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF integer TO "
            "integer = Map OF integer TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 64:\n"
            "\t\tm.insert(i, i * 3)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 2000:\n"
            "\t\tMUTABLE VALUE VARIABLE copy: Map OF "
            "integer TO integer = m\n"
            "\t\tcopy.insert(1000, i)\n"
            "\t\tBIND total + len(copy) + "
            "copy.get(63).value_or(0) TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(len(m))\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t probes =
            freya_vm_collection_probes() - probes_before;
        size_t allocations =
            freya_runtime_total_allocations() -
            allocations_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, cow.status,
                                      cow.diagnostics);
        TEST_ASSERT_EQUAL_STRING("508000\n64\n", cow.output);
        snprintf(message, sizeof message,
                 "copy-on-write loop examined %zu bucket "
                 "slots",
                 probes);
        TEST_ASSERT_TRUE_MESSAGE(probes <= (size_t)16000,
                                 message);
        snprintf(message, sizeof message,
                 "copy-on-write loop allocated %zu heap "
                 "objects",
                 allocations);
        TEST_ASSERT_TRUE_MESSAGE(allocations <= (size_t)2500,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The share bound: 2000 shares of the same map examine
       only the lookup probe per iteration, where
       re-inserting the clone examined a probe walk per
       entry. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[160];
        size_t probes_before = freya_vm_collection_probes();
        RunResult shared = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF integer TO "
            "integer = Map OF integer TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 64:\n"
            "\t\tm.insert(i, i * 3)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 2000:\n"
            "\t\tIMMUTABLE VALUE VARIABLE alias: SHARED "
            "Map OF integer TO integer = m.share()\n"
            "\t\tBIND total + len(alias) + "
            "alias.get(63).value_or(0) TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        size_t probes =
            freya_vm_collection_probes() - probes_before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, shared.status,
                                      shared.diagnostics);
        TEST_ASSERT_EQUAL_STRING("506000\n", shared.output);
        snprintf(message, sizeof message,
                 "share loop examined %zu bucket slots",
                 probes);
        TEST_ASSERT_TRUE_MESSAGE(probes <= (size_t)16000,
                                 message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
