#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: a map insert or remove whose previous
   value is wider than one word - a structure, tuple, or
   nested enumeration - fell back from the JIT probe to
   the general helper, which re-dispatched, re-hashed,
   and re-probed an entry the walk had already located,
   even though the wide get and get_or already finished
   in a specialized helper. The probe now branches a
   wide insert or remove to its own specialized helper
   with the entry (and, for a remove, its bucket slot)
   already located. A remove proves the compaction
   trigger clear in generated code before the payload
   check, so the helper never compacts, and the removed
   key check guards only the inline decrement: the
   helper finishes a sole-owner key or removed key
   release the inline form branches away from. The
   transfer and release order is the VM operands path
   exactly: an insert releases the key operand, moves
   the new value into the entry, and wraps the
   transferred previous value, never retained; a remove
   tombstones the entry and bucket, drops the live
   count, releases the removed key, and wraps the
   transferred previous value before releasing the key
   operand; both land the result in the receiver slot
   before ending the receiver temporary last, and the
   generated code drains any queued finalizer.
 *
 * The teeth are the JIT helper bound over a hot wide
   insert and remove loop, which the general helper
   breaks twice per round. Around them, exact behavior
   on the VM and the JIT: wide structure, tuple, and
   nested enumeration previous values through insert,
   remove, missing remove, and reinsert, with the
   extracted previous value isolated from the stored
   one; integer keys; sole-owner temporary keys on
   insert and remove, where the removed entry key also
   frees in the helper; the same key object as entry
   and operand; bare copy-on-write isolation and SHARED
   aliasing; a tombstoned map past the compaction floor
   with survivors in insertion order after a wide
   insert, remove, and reinsert at the tail; a cycle
   closing through a SHARED array inside a structure
   field, replaced and removed with no leak; and a wide
   insert inside a sort comparator, where the active
   sort guard keeps the general helper. */

static const char *behavior_source_head =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD maybe: Maybe OF (SHARED ARRAY OF Holder)\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Holder\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE points: Map OF string TO Point = Map OF string TO Point {}\n"
    "\tpoints.insert(\"p\", NEW Point(x: 11, y: 12))\n"
    "\tprint(points.insert(\"p\", NEW Point(x: 21, y: 22)).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(points.get_or(\"p\", NEW Point(x: -1, y: -1)).y)\n"
    "\tMUTABLE VALUE VARIABLE taken: Point = points.remove(\"p\").value_or(NEW Point(x: -1, y: -1))\n"
    "\tBIND 99 TO taken.x\n"
    "\tprint(taken.x)\n"
    "\tprint(points.get(\"p\").is_none())\n"
    "\tprint(points.remove(\"p\").is_none())\n"
    "\tpoints.insert(\"p\", NEW Point(x: 31, y: 32))\n"
    "\tprint(points.get_or(\"p\", NEW Point(x: -1, y: -1)).x)\n"
    "\n";

static const char *behavior_source_tail =
    "\tMUTABLE VALUE VARIABLE pairs: Map OF string TO (integer, string) = Map OF string TO (integer, string) {}\n"
    "\tpairs.insert(\"p\", (7, \"seven\"))\n"
    "\tprint(pairs.insert(\"p\", (8, \"eight\")).value_or((0, \"none\")).1)\n"
    "\tprint(pairs.remove(\"p\").value_or((0, \"none\")).0)\n"
    "\tprint(len(pairs))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE nested: Map OF string TO (Maybe OF Point) = Map OF string TO (Maybe OF Point) {}\n"
    "\tnested.insert(\"n\", Some(NEW Point(x: 13, y: 14)))\n"
    "\tprint(nested.insert(\"n\", None).value_or(None).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(nested.remove(\"n\").value_or(Some(NEW Point(x: -7, y: -7))).is_none())\n"
    "\tnested.insert(\"e\", None)\n"
    "\tprint(nested.remove(\"e\").value_or(Some(NEW Point(x: -7, y: -7))).is_none())\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE by_id: Map OF integer TO Point = Map OF integer TO Point {}\n"
    "\tby_id.insert(17, NEW Point(x: 17, y: 18))\n"
    "\tprint(by_id.insert(17, NEW Point(x: 27, y: 28)).value_or(NEW Point(x: -1, y: -1)).y)\n"
    "\tprint(by_id.remove(17).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE temp: Map OF string TO Point = Map OF string TO Point {}\n"
    "\ttemp.insert(\"ke\" + \"y\", NEW Point(x: 41, y: 42))\n"
    "\tprint(temp.insert(\"ke\" + \"y\", NEW Point(x: 43, y: 44)).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(temp.remove(\"ke\" + \"y\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(len(temp))\n"
    "\n"
    "\tIMMUTABLE VALUE VARIABLE key: string = \"same\" + \"key\"\n"
    "\tMUTABLE VALUE VARIABLE same: Map OF string TO Point = Map OF string TO Point {}\n"
    "\tsame.insert(key, NEW Point(x: 51, y: 52))\n"
    "\tprint(same.remove(key).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(len(same))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE bare: Map OF string TO Point = Map OF string TO Point { \"p\": NEW Point(x: 61, y: 62) }\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF string TO Point = bare\n"
    "\tprint(copy.insert(\"p\", NEW Point(x: 63, y: 64)).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(bare.get_or(\"p\", NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(copy.remove(\"p\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(len(bare))\n"
    "\tprint(len(copy))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO Point = Map OF string TO Point { \"p\": NEW Point(x: 71, y: 72) } AS SHARED Map OF string TO Point\n"
    "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO Point = shared\n"
    "\tprint(alias.insert(\"p\", NEW Point(x: 73, y: 74)).value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(shared.get_or(\"p\", NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(alias.remove(\"p\").value_or(NEW Point(x: -1, y: -1)).x)\n"
    "\tprint(len(shared))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE tomb: Map OF string TO Point = Map OF string TO Point {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 128:\n"
    "\t\ttomb.insert(\"key{i}\", NEW Point(x: i, y: i * 2))\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 128:\n"
    "\t\tIF i % 2 EQUAL 0:\n"
    "\t\t\ttomb.remove(\"key{i}\")\n"
    "\t\tEND\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(len(tomb))\n"
    "\tprint(tomb.get_or(\"key127\", NEW Point(x: -1, y: -1)).y)\n"
    "\tprint(tomb.insert(\"key127\", NEW Point(x: 127, y: 999)).value_or(NEW Point(x: -1, y: -1)).y)\n"
    "\tprint(tomb.remove(\"key127\").value_or(NEW Point(x: -1, y: -1)).y)\n"
    "\ttomb.insert(\"key127\", NEW Point(x: 127, y: 254))\n"
    "\tprint(tomb.keys() AT 63)\n"
    "\tprint(len(tomb))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE cycle_xs: SHARED ARRAY OF Holder = ARRAY END AS SHARED ARRAY OF Holder\n"
    "\tMUTABLE VALUE VARIABLE holder: Holder = NEW Holder(maybe: Some(cycle_xs), value: 42)\n"
    "\tcycle_xs.push(holder)\n"
    "\tMUTABLE VALUE VARIABLE holders: Map OF string TO Holder = Map OF string TO Holder {}\n"
    "\tholders.insert(\"h\", holder)\n"
    "\tprint(holders.insert(\"h\", NEW Holder(maybe: None, value: 43)).value_or(holder).value)\n"
    "\tprint(holders.remove(\"h\").value_or(holder).value)\n"
    "\tprint(len(cycle_xs))\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "11\n"
    "22\n"
    "99\n"
    "true\n"
    "true\n"
    "31\n"
    "seven\n"
    "8\n"
    "0\n"
    "13\n"
    "true\n"
    "true\n"
    "18\n"
    "27\n"
    "41\n"
    "43\n"
    "0\n"
    "51\n"
    "0\n"
    "61\n"
    "61\n"
    "63\n"
    "1\n"
    "0\n"
    "71\n"
    "73\n"
    "73\n"
    "0\n"
    "64\n"
    "254\n"
    "254\n"
    "999\n"
    "key127\n"
    "64\n"
    "42\n"
    "43\n"
    "1\n";

static const char *sort_source =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
    "END STRUCTURE Point\n"
    "\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = ARRAY 3, 1, 2 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE m: SHARED Map OF string TO Point = Map OF string TO Point { \"p\": NEW Point(x: 1, y: 2) } AS SHARED Map OF string TO Point\n"
    "\tMUTABLE VALUE VARIABLE done: boolean = FALSE\n"
    "\tDEFER print(m.get_or(\"p\", NEW Point(x: -1, y: -1)).x)\n"
    "\txs.sort(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE m, MUTABLE VALUE done (IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\t\tIF NOT done:\n"
    "\t\t\tBIND TRUE TO done\n"
    "\t\t\tm.insert(\"p\", NEW Point(x: 9, y: 9))\n"
    "\t\tEND\n"
    "\t\tRETURN a - b\n"
    "\tEND)\n"
    "\tprint(xs AT 0)\n"
    "END FUNCTION main\n";

void test_regression_275_map_wide_insert_remove(void) {
    size_t baseline = freya_runtime_live_objects();
    static char behavior_source[8192];
    int jit_enabled;
    strcpy(behavior_source, behavior_source_head);
    strcat(behavior_source, behavior_source_tail);
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        RunResult behavior = run_source_options(
            behavior_source, jit_enabled, 1);
        RunResult sorting = run_source_options(
            sort_source, jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, behavior.status, behavior.diagnostics);
        TEST_ASSERT_EQUAL_STRING(behavior_expected,
                                 behavior.output);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, sorting.status, sorting.diagnostics);
        TEST_ASSERT_EQUAL_STRING("1\n9\n", sorting.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The helper bound: 20000 rounds of wide insert,
       wide remove, and reinsert through a cached key
       finish in the probe and the specialized wide
       helpers, so the general helpers stay near the
       baseline loop where the fallback alone added two
       calls per round. */
    {
        char message[160];
        RunResult baseline_loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + 17 TO total\n"
            "\t\tBIND total + 17 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult hot = run_source_options(
            "PRIVATE STRUCTURE Point:\n"
            "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
            "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
            "END STRUCTURE Point\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE points: Map OF string TO Point = Map OF string TO Point {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 64:\n"
            "\t\tpoints.insert(\"key{i}\", NEW Point(x: i, y: i + 1))\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tIMMUTABLE VALUE VARIABLE key: string = \"key{17}\"\n"
            "\tIMMUTABLE VALUE VARIABLE fallback: Point = NEW Point(x: 17, y: 18)\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + MATCH points.insert(key, fallback) { CASE Some(IMMUTABLE VALUE p) THEN p.x, CASE None THEN -1 } TO total\n"
            "\t\tBIND total + MATCH points.remove(key) { CASE Some(IMMUTABLE VALUE p) THEN p.x, CASE None THEN -1 } TO total\n"
            "\t\tpoints.insert(key, fallback)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(
            0, baseline_loop.status,
            baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("680000\n", hot.output);
        snprintf(message, sizeof message,
                 "hot wide insert and remove loop added %zu "
                 "JIT helpers over the baseline loop",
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
