#include <stdio.h>
#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: map.get(key).value_or(default) allocated a Maybe
   enumeration for every lookup and then dispatched value_or on
   it, so the common lookup-with-default cost far more than
   indexing or contains on the same map. Map now has a get_or
   core method, and the compiler recognizes the get().value_or()
   shape and lowers both to a probe that leaves the stored
   value or void on the stack, the default expression, and a
   select: no Maybe allocation and no value_or dispatch. The
   cases below lock what the fusion must not change: the lookup
   happens before the default evaluates, so a default that
   mutates the map cannot change the answer; the default
   evaluates whether or not the key is present; an error in the
   default propagates even when the key is present, after the
   receiver and key side effects; a stored None or void is a
   value, not an absence; and generic, structure-field, and
   enumeration-valued maps keep their types. The allocation
   bound is the teeth: the unfused sequence allocates one Maybe
   payload slot per lookup and cannot meet it. */

static const char *VALUE_SOURCE =
    "FROM std IMPORT typing\n"
    "PRIVATE GENERIC FUNCTION lookup(IMMUTABLE VALUE m: SHARED Map OF K TO V, IMMUTABLE VALUE key: K, "
    "IMMUTABLE VALUE fallback: V) WHERE K: Hash, V: typing::AnyType RETURNS IMMUTABLE VALUE V:\n"
    "\tRETURN m.get_or(key, fallback)\n"
    "END FUNCTION lookup\n"
    "PRIVATE STRUCTURE Holder:\n"
    "\tPUBLIC MUTABLE VALUE FIELD scores: SHARED Map OF string TO integer\n"
    "END STRUCTURE Holder\n"
    "PRIVATE FUNCTION mutate(IMMUTABLE VALUE m: SHARED Map OF string TO integer, "
    "IMMUTABLE VALUE key: string, IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tprint(\"default {key}\")\n"
    "\tm.insert(key, value)\n"
    "\tRETURN 99\n"
    "END FUNCTION mutate\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: SHARED Map OF string TO integer = "
    "Map OF string TO integer { \"a\": 1 } AS SHARED Map OF string TO integer\n"
    "\tprint(m.get_or(\"a\", 9))\n"
    "\tprint(m.get_or(\"z\", 9))\n"
    "\tprint(m.get(\"a\").value_or(9))\n"
    "\tprint(m.get(\"z\").value_or(9))\n"
    "\tprint(lookup OF string AND integer(m, \"a\", 9))\n"
    "\tprint(lookup OF string AND integer(m, \"z\", 9))\n"
    "\tIMMUTABLE VALUE VARIABLE h: Holder = NEW Holder(scores: m)\n"
    "\tprint(h.scores.get_or(\"a\", 9))\n"
    "\tprint(h.scores.get(\"z\").value_or(9))\n"
    /* The default mutates the map after the lookup: the stored
       value wins for a present key, and the default wins for
       an absent key even though the default inserted it. */
    "\tprint(m.get(\"a\").value_or(mutate(m, \"a\", 50)))\n"
    "\tprint(m AT \"a\")\n"
    "\tprint(m.get(\"b\").value_or(mutate(m, \"b\", 60)))\n"
    "\tprint(m AT \"b\")\n"
    "\tprint(m.get_or(\"a\", mutate(m, \"a\", 70)))\n"
    "\tprint(m AT \"a\")\n"
    /* A stored None is a value: only an absent key takes the
       default, for both spellings. */
    "\tIMMUTABLE VALUE VARIABLE e: Map OF string TO (Maybe OF integer) = "
    "Map OF string TO (Maybe OF integer) "
    "{ \"x\": Some(3), \"y\": None }\n"
    "\tprint(e.get_or(\"x\", None).value_or(0))\n"
    "\tprint(e.get_or(\"y\", Some(8)).value_or(0))\n"
    "\tprint(e.get_or(\"z\", Some(8)).value_or(0))\n"
    "\tprint(e.get(\"y\").value_or(Some(8)).value_or(0))\n"
    "\tprint(e.get(\"z\").value_or(Some(8)).value_or(0))\n"
    /* Heap values survive the probe and the select with their
       ownership intact, present and absent. */
    "\tIMMUTABLE VALUE VARIABLE words: Map OF string TO string = "
    "Map OF string TO string { \"a\": \"stored\" }\n"
    "\tprint(words.get_or(\"a\", \"fallback\"))\n"
    "\tprint(words.get(\"z\").value_or(\"fallback\"))\n"
    "\tIMMUTABLE VALUE VARIABLE lists: Map OF string TO (ARRAY OF integer) = "
    "Map OF string TO (ARRAY OF integer) "
    "{ \"a\": ARRAY 4, 5 END }\n"
    "\tprint(lists.get_or(\"a\", ARRAY 9 END) AT 1)\n"
    "\tprint(lists.get(\"z\").value_or(ARRAY 9 END) AT 0)\n"
    "END FUNCTION main\n";

static const char *ORDER_SOURCE =
    "PRIVATE FUNCTION side(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tprint(\"side{x}\")\n"
    "\tRETURN x\n"
    "END FUNCTION side\n"
    "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE integer:\n"
    "\tprint(\"boom\")\n"
    "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
    "\tRETURN xs AT 5\n"
    "END FUNCTION boom\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE m: Map OF integer TO integer = "
    "Map OF integer TO integer { 1: 10 }\n"
    /* The default evaluates for a present key too, after the
       key, in both spellings. */
    "\tprint(m.get(side(1)).value_or(side(2)))\n"
    "\tprint(m.get(side(9)).value_or(side(3)))\n"
    "\tprint(m.get_or(side(1), side(4)))\n"
    /* An error in the default propagates even though the key
       is present, and nothing after it runs. */
    "\tprint(m.get_or(side(1), boom()))\n"
    "\tprint(\"unreached\")\n"
    "END FUNCTION main\n";

static const char *LOOP_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE m: Map OF integer TO integer = "
    "Map OF integer TO integer {}\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tm.insert(i, i * 3)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tBIND 0 TO i\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tBIND total + m.get(i % 100).value_or(0) + "
    "m.get_or(i % 100, 0) TO total\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static void assert_same_as_vm(const char *source, int status) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

void test_regression_191_map_get_or(void) {
    RunResult jit = run_source_options(VALUE_SOURCE, 1, 1);
    RunResult vm = run_source_options(VALUE_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "1\n9\n1\n9\n1\n9\n1\n9\n"
        "default a\n1\n50\n"
        "default b\n99\n60\n"
        "default a\n50\n70\n"
        "3\n0\n8\n0\n8\n"
        "stored\nfallback\n5\n9\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    /* The probe and select opcodes compile on the general JIT
       path; a declined opcode would leave main on the VM. */
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "get_or did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif

    /* Evaluation order and the first error are the unfused
       sequence's: key, then default, then the error. */
    assert_same_as_vm(ORDER_SOURCE, 1);
    {
        RunResult order = run_source_options(ORDER_SOURCE, 1, 1);
        TEST_ASSERT_EQUAL_STRING(
            "side1\nside2\n10\nside9\nside3\n3\n"
            "side1\nside4\n10\nside1\nboom\n",
            order.output);
        TEST_ASSERT_NOT_NULL(strstr(
            order.diagnostics,
            "array index 5 is out of bounds for length 1"));
    }

    /* Checker shape: arity and argument types are the map key
       and value types. */
    {
        RunResult bad = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE m: SHARED Map OF string TO integer = "
            "Map OF string TO integer { \"a\": 1 } AS SHARED Map OF string TO integer\n"
            "\tprint(m.get_or(\"a\"))\n"
            "\tprint(m.get_or(1, 2))\n"
            "\tprint(m.get_or(\"a\", \"x\"))\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT(1, bad.status);
        TEST_ASSERT_NOT_NULL(strstr(
            bad.diagnostics,
            "method 'get_or' expects 2 argument(s), found 1"));
        TEST_ASSERT_NOT_NULL(strstr(
            bad.diagnostics,
            "argument type mismatch: expected string, "
            "found integer"));
        TEST_ASSERT_NOT_NULL(strstr(
            bad.diagnostics,
            "argument type mismatch: expected integer, "
            "found string"));
    }

    /* No Maybe allocation per lookup: 2000 fused lookups stay
       far under the unfused sequence, which allocated one
       payload slot for every get(). */
    {
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(LOOP_SOURCE, 1, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("297000\n", loop.output);
        TEST_ASSERT_TRUE_MESSAGE(
            allocations < 500,
            "get_or allocated a Maybe per lookup");
    }
    assert_same_as_vm(LOOP_SOURCE, 0);
}
