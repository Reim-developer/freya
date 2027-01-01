#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: every hot map and set method paid the generic
   core-method dispatch - operands popped into copies,
   registered as memory-cap roots, judged by both sort-guard
   chains, copied again into a collection argument array,
   and the copy-on-write uniqueness proof even for a
   read-only get or contains - before the probe ran, and
   the get_or select took a JIT helper call of its own.
   The hot methods now dispatch straight off the operand
   stack when no sort comparator is running and no
   memory-cap recovery jump is armed, the probe hashes and
   compares flat keys inline, the option result builds
   inline for a single-word payload, and the select is
   inline native code with the helper as its fallback.

   The teeth are the generic-dispatch count over a hot
   insert/get/contains/remove and set loop (the generic
   dispatch counts every call there) and the JIT helper
   bound over a get_or loop (the select helper alone adds
   one call per iteration). Around them, exact behavior:
   previous values, missing keys, heap and SHARED option
   payloads, get_or fallbacks that free on release, bare
   copy-on-write isolation, SHARED aliasing, insertion
   order after remove and reinsert, and integer keys, on
   the JIT and on the VM. */

static const char *behavior_source =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO string = "
    "Map OF string TO string {}\n"
    "\tprint(m.insert(\"a\", \"one\").value_or(\"none\"))\n"
    "\tprint(m.insert(\"b\", \"bee\").value_or(\"none\"))\n"
    "\tprint(m.insert(\"a\", \"two\").value_or(\"none\"))\n"
    "\tIMMUTABLE VALUE VARIABLE got: Maybe OF string = "
    "m.get(\"a\")\n"
    "\tprint(got.value_or(\"missing\"))\n"
    "\tprint(m.get(\"zz\").value_or(\"missing\"))\n"
    "\tprint(m.contains(\"b\"))\n"
    "\tprint(m.contains(\"zz\"))\n"
    "\tprint(m.get(\"a\").value_or(\"fallback-\" + \"heap\"))\n"
    "\tprint(m.get(\"zz\").value_or(\"fallback-\" + \"heap\"))\n"
    "\tprint(m.remove(\"b\").value_or(\"none\"))\n"
    "\tprint(m.remove(\"b\").value_or(\"none\"))\n"
    "\tm.insert(\"c\", \"see\")\n"
    "\tm.insert(\"b\", \"bee2\")\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\tMUTABLE VALUE VARIABLE copy: Map OF string TO string = m\n"
    "\tcopy.insert(\"a\", \"copy\")\n"
    "\tcopy.remove(\"c\")\n"
    "\tprint(m.get(\"a\").value_or(\"missing\"))\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\tprint(copy.keys().join(\"|\"))\n"
    "\tIMMUTABLE VALUE VARIABLE shared: SHARED Map OF string "
    "TO string = m.share()\n"
    "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string "
    "TO string = shared\n"
    "\talias.insert(\"d\", \"dee\")\n"
    "\talias.remove(\"a\")\n"
    "\tprint(shared.keys().join(\"|\"))\n"
    "\tprint(len(m))\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF string = "
    "Set OF string {}\n"
    "\tprint(seen.add(\"x\"))\n"
    "\tprint(seen.add(\"x\"))\n"
    "\tprint(seen.add(\"y\"))\n"
    "\tprint(seen.contains(\"y\"))\n"
    "\tprint(seen.remove(\"x\"))\n"
    "\tprint(seen.remove(\"x\"))\n"
    "\tprint(seen.elements().join(\"|\"))\n"
    "\tMUTABLE VALUE VARIABLE ints: Map OF integer TO integer "
    "= Map OF integer TO integer {}\n"
    "\tints.insert(7, 70)\n"
    "\tints.insert(-3, 30)\n"
    "\tprint(ints.insert(7, 71).value_or(0))\n"
    "\tprint(ints.get(-3).value_or(0))\n"
    "\tprint(ints.contains(7))\n"
    "\tprint(ints.remove(7).value_or(0))\n"
    "\tprint(ints.contains(7))\n"
    "\tMUTABLE VALUE VARIABLE shared_values: Map OF string TO "
    "(SHARED ARRAY OF integer) = Map OF string TO "
    "(SHARED ARRAY OF integer) {}\n"
    "\tIMMUTABLE VALUE VARIABLE arr: SHARED ARRAY OF integer = "
    "ARRAY 1, 2, 3 END AS SHARED ARRAY OF integer\n"
    "\tshared_values.insert(\"k\", arr)\n"
    "\tprint(shared_values.get(\"k\").value_or("
    "ARRAY 9 END AS SHARED ARRAY OF integer) AT 1)\n"
    "\tprint(shared_values.insert(\"k\", arr).value_or("
    "ARRAY 9 END AS SHARED ARRAY OF integer) AT 2)\n"
    "END FUNCTION main\n";

static const char *behavior_expected =
    "none\n"
    "none\n"
    "one\n"
    "two\n"
    "missing\n"
    "true\n"
    "false\n"
    "two\n"
    "fallback-heap\n"
    "bee\n"
    "none\n"
    "a|c|b\n"
    "two\n"
    "a|c|b\n"
    "a|b\n"
    "c|b|d\n"
    "3\n"
    "true\n"
    "false\n"
    "true\n"
    "true\n"
    "true\n"
    "false\n"
    "y\n"
    "70\n"
    "30\n"
    "true\n"
    "71\n"
    "false\n"
    "2\n"
    "3\n";

void test_regression_260_map_dispatch_entry(void) {
    size_t baseline = freya_runtime_live_objects();
    int jit_enabled;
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

    /* The dispatch bound: a hot loop over the seven hot
       methods takes the generic dispatch zero times, on
       the JIT and on the VM. The keys and elements calls
       that would count are absent by construction. */
    for (jit_enabled = 0; jit_enabled <= 1; jit_enabled++) {
        char message[128];
        RunResult hot = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE seen: Set OF integer = "
            "Set OF integer {}\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tm.insert(\"alpha\", i)\n"
            "\t\tm.insert(\"beta\", i)\n"
            "\t\tIMMUTABLE VALUE VARIABLE got: Maybe OF "
            "integer = m.get(\"alpha\")\n"
            "\t\tBIND total + got.value_or(0) TO total\n"
            "\t\tIF m.contains(\"beta\"):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tseen.add(i % 97)\n"
            "\t\tIF seen.contains(42):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tseen.remove(i % 97)\n"
            "\t\tm.remove(\"beta\")\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(len(m))\n"
            "\tprint(len(seen))\n"
            "END FUNCTION main\n",
            jit_enabled, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200010206\n1\n0\n",
                                 hot.output);
        snprintf(message, sizeof message,
                 "hot collection loop took the generic "
                 "dispatch %zu times (jit %d)",
                 hot.stats.collection_generic_dispatches,
                 jit_enabled);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            0, hot.stats.collection_generic_dispatches, message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }

    /* The select bound: each get_or adds one JIT helper
       for the probe over the same loop without it; the
       select itself is inline, where the select helper
       alone added a second call per get_or. A heap
       fallback whose release would free it takes the
       helper instead, as the behavior program above
       exercises with a concatenated fallback. */
    {
        char message[128];
        RunResult baseline_loop = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND total + 7 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        RunResult select = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO "
            "integer = Map OF string TO integer {}\n"
            "\tm.insert(\"alpha\", 3)\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tBIND total + m.get(\"alpha\").value_or(7) "
            "TO total\n"
            "\t\tBIND total + m.get(\"missing\").value_or(7) "
            "TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, baseline_loop.status,
                                      baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, select.status,
                                      select.diagnostics);
        TEST_ASSERT_EQUAL_STRING("200000\n", select.output);
        snprintf(message, sizeof message,
                 "40000 get_or iterations added %zu JIT "
                 "helpers over the baseline loop",
                 select.stats.jit_helper_calls -
                     baseline_loop.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            select.stats.jit_helper_calls <=
                baseline_loop.stats.jit_helper_calls +
                    (size_t)60000,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
