#include <stdio.h>
#include <string.h>

#include "freya/value.h"
#include "unity.h"
#include "vm/internal.h"
#include "../test_util.h"

/* Regression: a string key hashed its bytes on every map or
   set operation. The hash worklist ran per insert, per get,
   per contains, and again for every stored key a growth,
   clone, remove, or equality walk rehashed, even when the
   same key object probed repeatedly - a variable key, a
   literal key, an interned JSON key. A string now caches
   its hash in its header at the first computation and the
   flat string and scalar keys hash directly instead of
   building the nested-key worklist, with every hash value
   exactly as before.

   The teeth are the hash counter bounds: 2000 prebuilt key
   objects inserted once and probed ten rounds each compute
   at most 2000 byte hashes, and cloning the warmed map
   computes none; without the cache the same work computes
   over 20000. Around the bounds, exact behavior for the
   hostile key shapes: empty, unicode, and long keys with a
   shared prefix, a collision group sharing low hash bits,
   remove and reinsert keeping insertion order, bare
   copy-on-write isolation, SHARED aliasing, and the
   uniquely owned string append invalidating the cache. */

static FreyaValue key_of(const char *prefix, size_t index) {
    char buffer[64];
    int length = snprintf(buffer, sizeof buffer, "%s%zu", prefix,
                          index);
    return freya_value_string(buffer, (size_t)length);
}

void test_regression_256_string_key_hash_cache(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult jit = run_source_options(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = "
        "Map OF string TO integer {}\n"
        "\tm.insert(EMPTY STRING, 1)\n"
        "\tm.insert(\"a\", 2)\n"
        "\tm.insert(\"aa\", 3)\n"
        "\tm.insert(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\", 4)\n"
        "\tm.insert(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab\", 5)\n"
        "\tm.insert(\"\xc3\xa9\", 6)\n"
        "\tm.insert(\"key\", 7)\n"
        "\tprint(m.get(EMPTY STRING).value_or(0))\n"
        "\tprint(m.get(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")"
        ".value_or(0))\n"
        "\tprint(m.get(\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab\")"
        ".value_or(0))\n"
        "\tprint(m.get(\"missing\").value_or(9))\n"
        "\tprint(m.keys().join(\"|\"))\n"
        "\tMUTABLE VALUE VARIABLE copy: Map OF string TO integer = m\n"
        "\tcopy.insert(\"new\", 8)\n"
        "\tprint(len(m))\n"
        "\tprint(len(copy))\n"
        "\tprint(m.contains(\"new\"))\n"
        "\tIMMUTABLE VALUE VARIABLE shared: SHARED Map OF string TO "
        "integer = m.share()\n"
        "\tIMMUTABLE VALUE VARIABLE alias: SHARED Map OF string TO "
        "integer = shared\n"
        "\talias.insert(\"shared-key\", 9)\n"
        "\tprint(shared.get(\"shared-key\").value_or(0))\n"
        "\tprint(len(m))\n"
        "\tm.remove(\"a\")\n"
        "\tprint(m.contains(\"a\"))\n"
        "\tm.insert(\"a\", 20)\n"
        "\tprint(m.keys().join(\"|\"))\n"
        "\tIMMUTABLE VALUE VARIABLE wanted: string = \"key\"\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 1000:\n"
        "\t\tBIND total + m.get(wanted).value_or(0) + "
        "m.get(\"key\").value_or(0) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tMUTABLE VALUE VARIABLE seen: Set OF string = "
        "Set OF string {}\n"
        "\tseen.add(\"x\")\n"
        "\tseen.add(\"x\")\n"
        "\tseen.add(EMPTY STRING)\n"
        "\tprint(len(seen))\n"
        "\tprint(seen.contains(\"x\"))\n"
        "END FUNCTION main\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "1\n"
        "4\n"
        "5\n"
        "9\n"
        "|a|aa|aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa|"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab|\xc3\xa9|key\n"
        "7\n"
        "8\n"
        "false\n"
        "9\n"
        "7\n"
        "false\n"
        "|aa|aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa|"
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab|\xc3\xa9|key|a\n"
        "14000\n"
        "2\n"
        "true\n",
        jit.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");

    /* The hash bound: each prebuilt key object hashes its
       bytes at most once across insert, ten probe rounds,
       and a spine clone. */
    {
        enum { KEYS = 2000, ROUNDS = 10 };
        FreyaValue keys[KEYS];
        FreyaValue map = freya_vm_map_new();
        size_t hashes_before = freya_vm_string_key_hashes();
        size_t hashes;
        int64_t total = 0;
        size_t i;
        size_t round;
        char message[128];
        for (i = 0; i < KEYS; i++) {
            keys[i] = key_of("key", i);
            freya_vm_map_insert_owned(
                &map, freya_value_retain(keys[i]),
                freya_value_integer((int64_t)i));
        }
        for (round = 0; round < ROUNDS; round++) {
            for (i = 0; i < KEYS; i++) {
                FreyaValue value = freya_vm_map_get_or_probe(
                    freya_value_retain(map),
                    freya_value_retain(keys[i]));
                TEST_ASSERT_EQUAL_INT(FREYA_TYPE_INTEGER,
                                      value.kind);
                total += value.integer_value;
            }
        }
        hashes = freya_vm_string_key_hashes() - hashes_before;
        snprintf(message, sizeof message,
                 "%d keys over %d probe rounds hashed %zu times",
                 KEYS, ROUNDS, hashes);
        TEST_ASSERT_TRUE_MESSAGE(hashes <= KEYS, message);
        /* TEST_ASSERT_TRUE, not the INT64 form: Unity
           compiles the 64-bit assertions out on 32-bit
           targets, which would fail the test there instead
           of checking the sum. */
        TEST_ASSERT_TRUE(total ==
                         (int64_t)ROUNDS * (KEYS - 1) * KEYS / 2);
        {
            FreyaValue clone = freya_vm_container_clone(&map);
            TEST_ASSERT_EQUAL_UINT(
                hashes, freya_vm_string_key_hashes() - hashes_before);
            TEST_ASSERT_EQUAL_UINT(KEYS,
                                   freya_vm_map_count(&clone));
            TEST_ASSERT_TRUE(
                freya_vm_collection_equal(&map, &clone));
            TEST_ASSERT_EQUAL_UINT(
                hashes, freya_vm_string_key_hashes() - hashes_before);
            freya_value_release(clone);
        }
        for (i = 0; i < KEYS; i++) {
            freya_value_release(keys[i]);
        }
        freya_value_release(map);
    }

    /* A collision group: keys selected for identical low
       hash bits probe one chain; every key still finds its
       own value, and a fresh equal key finds it too. */
    {
        enum { GROUP = 64 };
        FreyaValue group[GROUP];
        size_t found = 0;
        size_t candidate = 0;
        FreyaValue map = freya_vm_map_new();
        size_t i;
        while (found < GROUP) {
            FreyaValue key = key_of("collide", candidate++);
            if ((freya_vm_hash_value(&key) & 0xFF) == 0x5A) {
                group[found++] = key;
            } else {
                freya_value_release(key);
            }
        }
        for (i = 0; i < GROUP; i++) {
            freya_vm_map_insert_owned(
                &map, freya_value_retain(group[i]),
                freya_value_integer((int64_t)i + 100));
        }
        TEST_ASSERT_EQUAL_UINT(GROUP, freya_vm_map_count(&map));
        for (i = 0; i < GROUP; i++) {
            FreyaValue fresh = freya_value_string(
                group[i].string->data, group[i].string->length);
            FreyaValue value = freya_vm_map_get_or_probe(
                freya_value_retain(map), fresh);
            TEST_ASSERT_EQUAL_INT(FREYA_TYPE_INTEGER, value.kind);
            TEST_ASSERT_TRUE(value.integer_value ==
                             (int64_t)i + 100);
            freya_value_release(group[i]);
        }
        freya_value_release(map);
    }

    /* The uniquely owned append changes the bytes in place,
       so the cached hash must not survive it: the grown
       string hashes as its new contents and probes as the
       new key, not the old. */
    {
        FreyaValue grown = freya_value_string("ke", 2);
        FreyaValue fresh = freya_value_string("key", 3);
        FreyaValue map = freya_vm_map_new();
        FreyaValue value;
        (void)freya_vm_hash_value(&grown);
        grown = freya_value_string_append(
            grown, freya_value_string("y", 1));
        TEST_ASSERT_TRUE(freya_vm_hash_value(&grown) ==
                         freya_vm_hash_value(&fresh));
        freya_vm_map_insert_owned(&map, grown,
                                  freya_value_integer(3));
        value = freya_vm_map_get_or_probe(freya_value_retain(map),
                                          fresh);
        TEST_ASSERT_EQUAL_INT(FREYA_TYPE_INTEGER, value.kind);
        TEST_ASSERT_TRUE(value.integer_value == 3);
        freya_value_release(map);
    }

    /* Probe bound on the measured shape: 20000 fresh string
       keys inserted and probed once each examine a bounded
       number of bucket slots per operation, growth rebuilds
       included - the guard against a hash or probing change
       degrading the table toward quadratic. */
    {
        enum { KEYS = 20000 };
        FreyaValue map = freya_vm_map_new();
        size_t probes_before = freya_vm_collection_probes();
        size_t probes;
        int64_t total = 0;
        size_t i;
        char message[128];
        for (i = 0; i < KEYS; i++) {
            freya_vm_map_insert_owned(&map, key_of("key", i),
                                      freya_value_integer(
                                          (int64_t)i));
        }
        for (i = 0; i < KEYS; i++) {
            FreyaValue value = freya_vm_map_get_or_probe(
                freya_value_retain(map), key_of("key", i));
            total += value.integer_value;
        }
        probes = freya_vm_collection_probes() - probes_before;
        snprintf(message, sizeof message,
                 "%d inserts and probes examined %zu bucket slots",
                 KEYS, probes);
        TEST_ASSERT_TRUE_MESSAGE(probes <= (size_t)KEYS * 9,
                                 message);
        TEST_ASSERT_TRUE(total ==
                         (int64_t)(KEYS - 1) * KEYS / 2);
        freya_value_release(map);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked");
}
