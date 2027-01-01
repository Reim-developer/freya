#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: removing a map or set entry shifted every
   later entry down and rebuilt the whole bucket region, so
   removing n entries one by one examined O(n^2) bucket
   slots. A remove now tombstones the entry and its bucket
   in place and compacts only when tombstones outnumber
   live entries, so the same drain examines O(n) slots
   while survivors keep exact insertion order.

   The teeth are the probe bound on draining 4000 entries
   (the shifting remove examines millions of slots there)
   and the hot len sum after removes: the JIT len inline
   reads the count slot, whose high word now carries the
   used count, so a full-width read sums garbage. Around
   them, exact behavior: order after interleaved remove
   and reinsert, missing-key remove, bare copy-on-write
   isolation, SHARED aliasing, equality against a map
   built in live order, set order, and clear then reuse. */

void test_regression_259_map_remove_tombstone(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = "
        "Map OF string TO integer {}\n"
        "\tm.insert(\"a\", 1)\n"
        "\tm.insert(\"b\", 2)\n"
        "\tm.insert(\"c\", 3)\n"
        "\tm.insert(\"d\", 4)\n"
        "\tm.insert(\"e\", 5)\n"
        "\tm.remove(\"b\")\n"
        "\tm.remove(\"d\")\n"
        "\tprint(m.keys().join(\"|\"))\n"
        "\tprint(len(m))\n"
        "\tm.remove(\"missing\")\n"
        "\tprint(len(m))\n"
        "\tm.insert(\"b\", 20)\n"
        "\tprint(m.keys().join(\"|\"))\n"
        "\tprint(m.get(\"b\").value_or(0))\n"
        "\tprint(m.contains(\"d\"))\n"
        "\tMUTABLE VALUE VARIABLE copy: Map OF string TO integer = m\n"
        "\tcopy.remove(\"a\")\n"
        "\tprint(m.keys().join(\"|\"))\n"
        "\tprint(copy.keys().join(\"|\"))\n"
        "\tIMMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO "
        "integer = m.share()\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO "
        "integer = shared\n"
        "\talias.remove(\"c\")\n"
        "\tprint(shared.keys().join(\"|\"))\n"
        "\tprint(len(m))\n"
        "\tMUTABLE VALUE VARIABLE built: Map OF string TO integer = "
        "Map OF string TO integer {}\n"
        "\tbuilt.insert(\"a\", 1)\n"
        "\tbuilt.insert(\"c\", 3)\n"
        "\tbuilt.insert(\"e\", 5)\n"
        "\tbuilt.insert(\"b\", 20)\n"
        "\tprint(m EQUAL built)\n"
        "\tMUTABLE VALUE VARIABLE seen: Set OF string = "
        "Set OF string {}\n"
        "\tseen.add(\"x\")\n"
        "\tseen.add(\"y\")\n"
        "\tseen.add(\"z\")\n"
        "\tseen.remove(\"y\")\n"
        "\tseen.add(\"y\")\n"
        "\tprint(seen.elements().join(\"|\"))\n"
        "\tprint(len(seen))\n"
        "\tm.clear()\n"
        "\tprint(len(m))\n"
        "\tm.insert(\"fresh\", 9)\n"
        "\tprint(m.keys().join(\"|\"))\n"
        "\tMUTABLE VALUE VARIABLE big: Map OF string TO integer = "
        "Map OF string TO integer {}\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tbig.insert(\"key{i}\", i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 150:\n"
        "\t\tbig.remove(\"key{i}\")\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 100000:\n"
        "\t\tBIND total + len(big) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(big.keys() AT 0)\n"
        "\tprint(big.keys() AT 49)\n"
        "END FUNCTION main\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "a|c|e\n"
        "3\n"
        "3\n"
        "a|c|e|b\n"
        "20\n"
        "false\n"
        "a|c|e|b\n"
        "c|e|b\n"
        "a|e|b\n"
        "4\n"
        "true\n"
        "x|z|y\n"
        "3\n"
        "0\n"
        "fresh\n"
        "5000000\n"
        "key150\n"
        "key199\n",
        jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* The probe bound: insert 4000 string keys and drain
       them in insertion order. Tombstone removes plus the
       halving compactions examine a bounded number of
       bucket slots per operation; the shifting remove
       rebuilt the bucket region on every remove and
       examined millions. */
    {
        size_t probes_before = freya_vm_collection_probes();
        size_t probes;
        char message[128];
        RunResult drain = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = "
            "Map OF string TO integer {}\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 4000:\n"
            "\t\tm.insert(\"key{i}\", i)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tBIND 0 TO i\n"
            "\tWHILE i LESS THAN 4000:\n"
            "\t\tm.remove(\"key{i}\")\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(len(m))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, drain.status,
                                      drain.diagnostics);
        TEST_ASSERT_EQUAL_STRING("0\n", drain.output);
        probes = freya_vm_collection_probes() - probes_before;
        snprintf(message, sizeof message,
                 "4000 inserts and removes examined %zu bucket "
                 "slots",
                 probes);
        TEST_ASSERT_TRUE_MESSAGE(probes <= (size_t)4000 * 12,
                                 message);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
