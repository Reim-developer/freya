#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: the JIT inline collection probe hashed an
   uncached string key inline only at 16 bytes or fewer
   and compared a candidate key inline only from 4 to 16
   bytes, so every map or set operation on a longer string
   key - a cached key included, at the candidate compare -
   fell back to the general helper and re-ran the whole
   probe in C. The probe now finishes long keys in native
   code on x86-64 and ARM64: an uncached key hashes
   through hash_bytes' exact 16-byte fold loop and tail
   load into the header cache, and a candidate compares
   in 8-byte chunks under the same final overlapping head
   and tail pair the 8-to-16 path makes, so every byte
   compares and no load leaves the string. Hash values,
   bucket placement, insertion order, and diagnostics are
   unchanged; a candidate under 4 bytes and every other
   shape the inline walk cannot finish still take the
   helper with the operands intact.
 *
 * The teeth are the JIT helper bounds: a hot loop of
   long-key insert, get, contains, get_or, remove and
   reinsert, and set add and contains adds only warmup
   helpers over the same loop without the collection
   operations, and fresh-map long interpolated-key
   inserts stay under a bound the per-insert helper alone
   breaks by eight calls per round. Around them, exact
   behavior on the VM and the JIT: key lengths across
   15, 16, 17, 24, 32, and 33 bytes and past them,
   near-miss keys differing in the first, middle, and
   last bytes, replace, remove and reinsert over a
   tombstone, fresh interpolated keys through growth,
   set add, contains, and remove, copy-on-write
   isolation, and SHARED aliasing. */

static const char *behavior_source =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
    "\tm.insert(\"123456789012345\", 15)\n"
    "\tm.insert(\"1234567890123456\", 16)\n"
    "\tm.insert(\"12345678901234567\", 17)\n"
    "\tm.insert(\"123456789012345678901234\", 24)\n"
    "\tm.insert(\"12345678901234567890123456789012\", 32)\n"
    "\tm.insert(\"123456789012345678901234567890123\", 33)\n"
    "\tm.insert(\"a-very-long-map-key-prefix-alpha-suffix\", 40)\n"
    "\tm.insert(\"a-very-long-map-key-prefix-beta--suffix\", 41)\n"
    "\tm.insert(\"a-very-long-map-key-prefix-alpha-suffix-with-a-long-tail-0123456789\", 70)\n"
    "\tprint(m.get(\"123456789012345\").value_or(-1))\n"
    "\tprint(m.get(\"1234567890123456\").value_or(-1))\n"
    "\tprint(m.get(\"12345678901234567\").value_or(-1))\n"
    "\tprint(m.get(\"123456789012345678901234\").value_or(-1))\n"
    "\tprint(m.get(\"12345678901234567890123456789012\").value_or(-1))\n"
    "\tprint(m.get(\"123456789012345678901234567890123\").value_or(-1))\n"
    "\tprint(m.get(\"a-very-long-map-key-prefix-alpha-suffix\").value_or(-1))\n"
    "\tprint(m.get(\"a-very-long-map-key-prefix-beta--suffix\").value_or(-1))\n"
    "\tprint(m.get(\"a-very-long-map-key-prefix-alpha-suffix-with-a-long-tail-0123456789\").value_or(-1))\n"
    "\tprint(m.contains(\"a-very-long-map-key-prefix-alpha-suffix\"))\n"
    "\tprint(m.contains(\"a-very-long-map-key-prefix-alpha-suffiy\"))\n"
    "\tprint(m.contains(\"a-very-long-map-key-prefix-gamma-suffix\"))\n"
    "\tprint(m.contains(\"b-very-long-map-key-prefix-alpha-suffix\"))\n"
    "\tprint(m.get_or(\"a-very-long-map-key-prefix-beta--suffix\", -1))\n"
    "\tprint(m.get_or(\"a-very-long-map-key-prefix-delta-suffix\", -9))\n"
    "\tprint(m.insert(\"a-very-long-map-key-prefix-alpha-suffix\", 400).value_or(-1))\n"
    "\tprint(m.get(\"a-very-long-map-key-prefix-alpha-suffix\").value_or(-1))\n"
    "\tprint(len(m))\n"
    "\tprint(m.remove(\"12345678901234567\").value_or(-1))\n"
    "\tprint(m.remove(\"12345678901234567\").value_or(-1))\n"
    "\tprint(m.contains(\"12345678901234567\"))\n"
    "\tm.insert(\"12345678901234567\", 170)\n"
    "\tprint(m.get(\"12345678901234567\").value_or(-1))\n"
    "\tprint(m.keys().join(\"|\"))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE fresh: Map OF string TO integer = Map OF string TO integer {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\tfresh.insert(\"a-very-long-fresh-key-prefix-{i}-suffix\", i)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\n"
    "\tWHILE i LESS THAN 64:\n"
    "\t\tBIND total + fresh.get(\"a-very-long-fresh-key-prefix-{i}-suffix\").value_or(-100) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\n"
    "\tprint(total)\n"
    "\tprint(len(fresh))\n"
    "\tprint(fresh.contains(\"a-very-long-fresh-key-prefix-{64}-suffix\"))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE seen: Set OF string = Set OF string {}\n"
    "\tprint(seen.add(\"a-very-long-set-element-prefix-alpha\"))\n"
    "\tprint(seen.add(\"a-very-long-set-element-prefix-alpha\"))\n"
    "\tprint(seen.add(\"a-very-long-set-element-prefix-beta-\"))\n"
    "\tprint(seen.contains(\"a-very-long-set-element-prefix-alpha\"))\n"
    "\tprint(seen.contains(\"a-very-long-set-element-prefix-gamma\"))\n"
    "\tprint(seen.remove(\"a-very-long-set-element-prefix-alpha\"))\n"
    "\tprint(seen.contains(\"a-very-long-set-element-prefix-alpha\"))\n"
    "\tprint(len(seen))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE alias: Map OF string TO integer = m\n"
    "\talias.insert(\"a-very-long-map-key-prefix-alpha-suffix\", 401)\n"
    "\tprint(m.get(\"a-very-long-map-key-prefix-alpha-suffix\").value_or(-1))\n"
    "\tprint(alias.get(\"a-very-long-map-key-prefix-alpha-suffix\").value_or(-1))\n"
    "\n"
    "\tMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO integer = (Map OF string TO integer {}).share()\n"
    "\tshared.insert(\"a-very-long-shared-map-key-alpha\", 1)\n"
    "\tMUTABLE VALUE VARIABLE shared_alias: SHARED Map OF string TO integer = shared\n"
    "\tshared_alias.insert(\"a-very-long-shared-map-key-alpha\", 2)\n"
    "\tprint(shared.get(\"a-very-long-shared-map-key-alpha\").value_or(-1))\n"
    "\tprint(shared.remove(\"a-very-long-shared-map-key-alpha\").value_or(-1))\n"
    "\tprint(len(shared))\n"
    "END FUNCTION main\n"
    "";

static const char *behavior_expected =
    "15\n"
    "16\n"
    "17\n"
    "24\n"
    "32\n"
    "33\n"
    "40\n"
    "41\n"
    "70\n"
    "true\n"
    "false\n"
    "false\n"
    "false\n"
    "41\n"
    "-9\n"
    "40\n"
    "400\n"
    "9\n"
    "17\n"
    "-1\n"
    "false\n"
    "170\n"
    "123456789012345|1234567890123456|"
    "123456789012345678901234|"
    "12345678901234567890123456789012|"
    "123456789012345678901234567890123|"
    "a-very-long-map-key-prefix-alpha-suffix|"
    "a-very-long-map-key-prefix-beta--suffix|"
    "a-very-long-map-key-prefix-alpha-suffix-with-a-"
    "long-tail-0123456789|12345678901234567\n"
    "2016\n"
    "64\n"
    "false\n"
    "true\n"
    "false\n"
    "true\n"
    "true\n"
    "false\n"
    "true\n"
    "false\n"
    "1\n"
    "400\n"
    "401\n"
    "2\n"
    "2\n"
    "0\n"
    "";

void test_regression_270_map_long_key_jit_inline(void) {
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

    /* The helper bound: 20000 iterations of long-key
       insert, get, contains, get_or, remove and reinsert,
       and set add and contains add only warmup helpers
       over the same loop without the collection
       operations, where the per-operation helper alone
       added nine calls per iteration. The literal keys
       are immortal, so their hash recomputes inline on
       every operation and the candidate compare runs the
       chunk loop every time. */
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
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tm.insert(\"a-very-long-map-key-alpha-suffix\", "
            "1)\n"
            "\tseen.add(\"a-very-long-set-element-alpha\")\n"
            "\tWHILE i LESS THAN 20000:\n"
            "\t\tm.insert(\"a-very-long-map-key-alpha-"
            "suffix\", i)\n"
            "\t\tm.insert(\"a-very-long-map-key-beta--"
            "suffix\", i)\n"
            "\t\tBIND total + m.get(\"a-very-long-map-key-"
            "alpha-suffix\").value_or(0) % 7 TO total\n"
            "\t\tIF m.contains(\"a-very-long-map-key-beta--"
            "suffix\"):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND total + m.get_or(\"a-very-long-map-"
            "key-alpha-suffix\", 0) % 7 TO total\n"
            "\t\tIF seen.add(\"a-very-long-set-element-"
            "alpha\"):\n"
            "\t\t\tBIND total + 100 TO total\n"
            "\t\tEND\n"
            "\t\tIF seen.contains(\"a-very-long-set-"
            "element-alpha\"):\n"
            "\t\t\tBIND total + 1 TO total\n"
            "\t\tEND\n"
            "\t\tBIND total + m.remove(\"a-very-long-map-"
            "key-beta--suffix\").value_or(0) % 7 TO total\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(total)\n"
            "\tprint(len(m))\n"
            "\tprint(len(seen))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, baseline_loop.status,
                                      baseline_loop.diagnostics);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, hot.status,
                                      hot.diagnostics);
        snprintf(message, sizeof message,
                 "hot long-key loop added %zu JIT helpers "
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
       long interpolated keys each round hashes each
       uncached key and appends inline between growths,
       so the helpers stay under fifteen per round - the
       eight interpolations, the map build, and growths -
       where the per-insert helper alone added eight
       more. */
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
            "\t\t\tm.insert(\"a-very-long-fresh-key-{j}-"
            "suffix\", j)\n"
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
                 "fresh long-key insert loop took %zu JIT "
                 "helpers",
                 fresh.stats.jit_helper_calls);
        TEST_ASSERT_TRUE_MESSAGE(
            fresh.stats.jit_helper_calls <= (size_t)300000,
            message);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked");
    }
}
