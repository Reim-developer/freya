#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: the hot map and set methods and the get_or
   probe each paid one JIT helper call per operation, so a
   loop over insert, get, contains, and add crossed into C
   for every probe even though the bucket walk itself is a
   few loads and compares. The probe now runs in native
   code on x86-64 and ARM64: triangular probing over the
   packed bucket slots, tombstones stepped over and
   remembered for placement, flat keys hashed inline (a
   string from its header cache or, uncached at 16 bytes
   or fewer, through the same byte hash into the cache),
   candidate keys compared by identity, length, and bytes
   or by payload, a new entry appended at the used end in
   insertion order, and a remove leaving the entry and
   bucket tombstones. Every shape the inline walk cannot
   finish with the helper's exact semantics - a queued
   finalizer, an active sort comparator, a non-flat or
   long uncached key, a copy-on-write receiver, a release
   that would free, a wide or SHARED option payload, a
   growth, a compaction - takes the general helper with
   the operands intact.
 *
 * The teeth are the JIT helper bound over a hot loop of
 * the seven methods plus get_or (the helper alone adds
 * one call per operation there) and the same bound over
 * fresh-map interpolated-key inserts. Around them, exact
 * behavior on the JIT and the VM: key lengths across the
 * inline byte compare, fresh interpolated keys, integer,
 * i32, u64, character, and boolean keys, wide struct
 * payloads, copy-on-write isolation, SHARED aliasing,
 * insertion order after remove and reinsert, growth and
 * compaction, set order, and heap get_or fallbacks. A
 * comparator that inserts into an unrelated map while a
 * sort guard is active still succeeds through the helper.
 */

static const char *behavior_source_a =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map "
    "OF string TO integer {}\n"
    "\tm.insert(\"a\", 1)\n"
    "\tm.insert(\"abc\", 3)\n"
    "\tm.insert(\"abcd\", 4)\n"
    "\tm.insert(\"alpha\", 5)\n"
    "\tm.insert(\"12345678\", 8)\n"
    "\tm.insert(\"1234567890123456\", 16)\n"
    "\tm.insert(\"12345678901234567\", 17)\n"
    "\tm.insert(\"a-very-long-key-that-exceeds-sixteen-bytes\", 40)\n"
    "\tprint(m.get(\"a\").value_or(-1))\n"
    "\tprint(m.get(\"abc\").value_or(-1))\n"
    "\tprint(m.get(\"abcd\").value_or(-1))\n"
    "\tprint(m.get(\"alpha\").value_or(-1))\n"
    "\tprint(m.get(\"12345678\").value_or(-1))\n"
    "\tprint(m.get(\"1234567890123456\").value_or(-1))\n"
    "\tprint(m.get(\"12345678901234567\").value_or(-1))\n"
    "\tprint(m.get(\"a-very-long-key-that-exceeds-"
    "sixteen-bytes\").value_or(-1))\n"
    "\tprint(m.contains(\"alpha\"))\n"
    "\tprint(m.contains(\"alphb\"))\n"
    "\tprint(m.contains(\"1234567890123457\"))\n"
    "\tprint(m.insert(\"alpha\", 50).value_or(-1))\n"
    "\tprint(m.get(\"alpha\").value_or(-1))\n"
    "\tprint(m.remove(\"abcd\").value_or(-1))\n"
    "\tprint(m.remove(\"abcd\").value_or(-1))\n"
    "\tm.insert(\"abcd\", 44)\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\tMUTABLE VALUE VARIABLE fresh: Map OF string TO integer = "
    "Map OF string TO integer {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 40:\n"
    "\t\tfresh.insert(\"key{i}\", i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tIMMUTABLE VALUE VARIABLE probe_key: string = \"key{17}\"\n"
    "\tprint(fresh.get(probe_key).value_or(-1))\n"
    "\tprint(fresh.contains(\"key{17}\"))\n"
    "\tprint(fresh.get_or(\"key{39}\", -1))\n"
    "\tprint(fresh.get_or(\"key{40}\", -1))\n"
    "\tprint(len(fresh))\n"
    "\tBIND 0 TO i\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tWHILE i LESS THAN 40:\n"
    "\t\tBIND total + fresh.get(\"key{i}\").value_or(0) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tMUTABLE VALUE VARIABLE ints: Map OF integer TO string = "
    "Map OF integer TO string {}\n"
    "\tints.insert(-7, \"neg\")\n"
    "\tints.insert(0, \"zero\")\n"
    "\tints.insert(123456789, \"big\")\n"
    "\tprint(ints.get(-7).value_or(\"none\"))\n"
    "\tprint(ints.insert(0, \"ZERO\").value_or(\"none\"))\n"
    "\tprint(ints.contains(123456789))\n"
    "\tprint(ints.remove(-7).value_or(\"none\"))\n"
    "\tprint(ints.contains(-7))\n"
    "\tMUTABLE VALUE VARIABLE small: Map OF i32 TO integer = "
    "Map OF i32 TO integer {}\n"
    "\tsmall.insert(5 AS i32, 50)\n"
    "\tsmall.insert(-5 AS i32, 51)\n"
    "\tprint(small.get(5 AS i32).value_or(-1))\n"
    "\tprint(small.contains(-5 AS i32))\n"
    "\tMUTABLE VALUE VARIABLE big: Map OF u64 TO integer = Map "
    "OF u64 TO integer {}\n"
    "\tbig.insert(9223372036854775807 AS u64, 9)\n"
    "\tprint(big.get(9223372036854775807 AS u64).value_or(-1))\n"
    "\tprint(big.contains(0 AS u64))\n"
    "\tMUTABLE VALUE VARIABLE chars: Map OF character TO "
    "integer = Map OF character TO integer {}\n"
    "\tchars.insert('x', 24)\n"
    "\tprint(chars.get('x').value_or(-1))\n"
    "\tprint(chars.contains('y'))\n"
    "\tMUTABLE VALUE VARIABLE bools: Map OF boolean TO integer "
    "= Map OF boolean TO integer {}\n"
    "\tbools.insert(TRUE, 1)\n"
    "\tbools.insert(FALSE, 0)\n"
    "\tprint(bools.get(TRUE).value_or(-1))\n"
    "\tprint(bools.get(FALSE).value_or(-1))\n"
    "\tMUTABLE VALUE VARIABLE points: Map OF string TO Point = "
    "Map OF string TO Point {}\n"
    "\tpoints.insert(\"p\", NEW Point(x: 3, y: 4))\n"
    "\tIMMUTABLE VALUE VARIABLE got_point: Maybe OF Point = points.get(\"p\")\n"
    "\tprint(got_point.value_or(NEW Point(x: 0, y: 0)).x)\n";

static const char *behavior_source_b =
    "\tprint(points.insert(\"p\", NEW Point(x: 5, y: "
    "6)).value_or(NEW Point(x: 0, y: 0)).y)\n"
    "\tprint(points.remove(\"p\").value_or(NEW Point(x: 0, y: 0)).x)\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF string TO integer = m\n"
    "\tcopy.insert(\"alpha\", 999)\n"
    "\tcopy.remove(\"a\")\n"
    "\tprint(m.get(\"alpha\").value_or(-1))\n"
    "\tprint(m.contains(\"a\"))\n"
    "\tprint(copy.get(\"alpha\").value_or(-1))\n"
    "\tIMMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO "
    "integer = m.share()\n"
    "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO "
    "integer = shared\n"
    "\talias.insert(\"shared-key\", 77)\n"
    "\tprint(shared.get(\"shared-key\").value_or(-1))\n"
    "\talias.remove(\"alpha\")\n"
    "\tprint(shared.contains(\"alpha\"))\n"
    "\tprint(m.contains(\"alpha\"))\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF string = Set OF string {}\n"
    "\tprint(seen.add(\"one\"))\n"
    "\tprint(seen.add(\"one\"))\n"
    "\tprint(seen.add(\"two\"))\n"
    "\tprint(seen.contains(\"two\"))\n"
    "\tprint(seen.remove(\"one\"))\n"
    "\tprint(seen.remove(\"one\"))\n"
    "\tprint(seen.elements().join(\"|\"))\n"
    "\tMUTABLE VALUE VARIABLE numbers: Set OF integer = Set OF integer {}\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tnumbers.add(i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tIF i % 2 LESS THAN 1:\n"
    "\t\t\tnumbers.remove(i)\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(numbers))\n"
    "\tprint(numbers.contains(51))\n"
    "\tprint(numbers.contains(50))\n"
    "\tBIND 100 TO i\n"
    "\tWHILE i LESS THAN 160:\n"
    "\t\tnumbers.add(i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(numbers))\n"
    "\tprint(numbers.contains(159))\n"
    "\tMUTABLE VALUE VARIABLE grow: Map OF integer TO integer = "
    "Map OF integer TO integer {}\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 300:\n"
    "\t\tgrow.insert(i, i * 2)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tBIND 0 TO i\n"
    "\tBIND 0 TO total\n"
    "\tWHILE i LESS THAN 300:\n"
    "\t\tBIND total + grow.get(i).value_or(0) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 250:\n"
    "\t\tgrow.remove(i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(grow))\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 250:\n"
    "\t\tgrow.insert(i, i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(grow))\n"
    "\tprint(grow.get(249).value_or(-1))\n"
    "\tprint(grow.get(299).value_or(-1))\n"
    "\tMUTABLE VALUE VARIABLE heap_values: Map OF string TO "
    "string = Map OF string TO string {}\n"
    "\theap_values.insert(\"k\", \"value-\" + \"one\")\n"
    "\tprint(heap_values.get_or(\"k\", \"fallback-\" + \"heap\"))\n"
    "\tprint(heap_values.get_or(\"missing\", \"fallback-\" + \"heap\"))\n"
    "\tprint(heap_values.insert(\"k\", \"value-\" + "
    "\"two\").value_or(\"none\"))\n"
    "\tprint(heap_values.remove(\"k\").value_or(\"none\"))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "1\n"
    "3\n"
    "4\n"
    "5\n"
    "8\n"
    "16\n"
    "17\n"
    "40\n"
    "true\n"
    "false\n"
    "false\n"
    "5\n"
    "50\n"
    "4\n"
    "-1\n"
    "a|abc|alpha|12345678|1234567890123456|"
    "12345678901234567|a-very-long-key-that-exceeds-"
    "sixteen-bytes|abcd\n"
    "17\n"
    "true\n"
    "39\n"
    "-1\n"
    "40\n"
    "780\n"
    "neg\n"
    "zero\n"
    "true\n"
    "neg\n"
    "false\n"
    "50\n"
    "true\n"
    "9\n"
    "false\n"
    "24\n"
    "false\n"
    "1\n"
    "0\n"
    "3\n"
    "4\n"
    "5\n"
    "50\n"
    "true\n"
    "999\n"
    "77\n"
    "false\n"
    "true\n"
    "true\n"
    "false\n"
    "true\n"
    "true\n"
    "true\n"
    "false\n"
    "two\n"
    "50\n"
    "true\n"
    "false\n"
    "110\n"
    "true\n"
    "89700\n"
    "50\n"
    "300\n"
    "249\n"
    "598\n"
    "value-one\n"
    "fallback-heap\n"
    "value-one\n"
    "value-two\n";

void test_regression_262_map_probe_jit_inline(void) {
    size_t baseline = freya_runtime_live_objects();
    static char behavior_source[8192];
    int jit_enabled;
    snprintf(behavior_source, sizeof behavior_source, "%s%s",
             behavior_source_a, behavior_source_b);
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, behavior.status,
                                      behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The helper bound: 20000 iterations of insert, get,
       contains, get_or, set add, set contains, remove and
       reinsert, and integer insert, get, and contains add
       only warmup helpers over the same loop without the
       collection operations, where the per-operation
       helper alone added ten calls per iteration. */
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
            "\tMUTABLE VALUE VARIABLE ints: Map OF integer "
            "TO integer = Map OF integer TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tm.insert(\"alpha\", 1)\n"
            "\tseen.add(\"alpha\")\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tm.insert(\"alpha\", i)\n"
            "\t\tm.insert(\"beta\", i)\n"
            "\t\tBIND total + m.get(\"alpha\").value_or(0) "
            "% 7 TO total\n"
            "\t\tIF m.contains(\"beta\"):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND total + m.get_or(\"alpha\", 0) % 7 "
            "TO total\n"
            "\t\tIF seen.add(\"alpha\"):\n"
            "\t\t\tBIND total + 100 TO total\n"
            "\t\tEND\n"
            "\t\tIF seen.contains(\"alpha\"):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND total + m.remove(\"beta\")"
            ".value_or(0) % 7 TO total\n"
            "\t\tints.insert(i % 64, i)\n"
            "\t\tBIND total + ints.get(i % 64).value_or(0) "
            "% 7 TO total\n"
            "\t\tIF ints.contains(i % 64):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(len(m))\n"
            "\tprint(m.keys().join(\"|\"))\n"
            "\tprint(len(seen))\n"
            "\tprint(len(ints))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, baseline_loop.status,
                                      baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        snprintf(message, sizeof message,
                 "hot collection loop added %zu JIT helpers "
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

    /* The fresh-insert bound: building a fresh map from
       interpolated keys each round hashes each uncached
       key and appends inline between growths, so the
       helpers stay under fifteen per round - the eight
       interpolations, the map build, and growths - where
       the per-insert helper alone added eight more. */
    {
        char message[160];
        RunResult fresh = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tMUTABLE VALUE VARIABLE m: Map OF string "
            "TO integer = Map OF string TO integer {}\n"
            "\t\tMUTABLE VALUE VARIABLE j: integer = 0\n"
            "\t\tWHILE j LESS THAN 8:\n"
            "\t\t\tm.insert(\"k{j}\", j)\n"
            "\t\t\tBIND j + 1 TO j\n"
            "\t\tEND\n"
            "\t\tBIND total + len(m) TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, fresh.status,
                                      fresh.diagnostics);
        TEST_ASSERT_EQUAL_STRING("160000\n", fresh.output);
        snprintf(message, sizeof message,
                 "fresh insert loop took %zu JIT helpers",
                 fresh.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            fresh.stats.jit_helper_calls <= (size_t)300000,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* A sort comparator inserting into an unrelated map
       while the sort guard is active takes the helper and
       succeeds, on the JIT and on the VM. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult sorted = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer "
            "= ARRAY 3, 1, 2 END\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE done: boolean = "
            "FALSE\n"
            "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE "
            "VALUE m, MUTABLE VALUE done (IMMUTABLE VALUE "
            "a: integer, IMMUTABLE VALUE b: integer) "
            "RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tIF NOT done:\n"
            "\t\t\tBIND TRUE TO done\n"
            "\t\t\tm.insert(\"during\", 1)\n"
            "\t\tEND\n"
            "\t\tRETURN a - b\n"
            "\tEND)\n"
            "\tprint(xs AT 0)\n"
            "\tprint(xs AT 2)\n"
            "\tprint(m.get(\"during\").value_or(-1))\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, sorted.status,
                                      sorted.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1\n3\n1\n", sorted.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
