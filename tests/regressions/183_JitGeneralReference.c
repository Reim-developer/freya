#include "freya/gc.h"
#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: reference signatures and the reference opcodes
   stayed on the VM because general-path eligibility declined
   them, so a hot alias loop or a hot REFERENCE parameter call
   never compiled. The general path now emits MAKE_REFERENCE,
   DEREF_REFERENCE, EQ_IDENTITY, NE_IDENTITY,
   LOAD_REFERENCE_PATH, and STORE_PATH_RAW through the shared
   VM handlers, and local load/store dereference reference
   cells inline. The scalar path still declines a reference
   signature: bump_int below looks scalar by pointee kind, and
   only the general path keeps its alias exact. The JIT
   threshold is forced to one call so every function here
   compiles immediately, and the compiled count proves the
   reference functions are native rather than VM fallback. */

static const char *REFERENCE_SOURCE =
    "PRIVATE STRUCTURE Counter:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Counter\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "\tPUBLIC MUTABLE REFERENCE FIELD next: Maybe OF Node = None\n"
    "END STRUCTURE Node\n"
    "PRIVATE FUNCTION bump(IMMUTABLE REFERENCE counter: Counter) RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND counter.value + 1 TO counter.value\n"
    "END FUNCTION bump\n"
    "PRIVATE FUNCTION bump_int(IMMUTABLE REFERENCE x: integer) RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND x + 1 TO x\n"
    "END FUNCTION bump_int\n"
    "PRIVATE FUNCTION local_ref() RETURNS IMMUTABLE REFERENCE integer:\n"
    "\tMUTABLE VALUE VARIABLE n: integer = 41\n"
    "\tRETURN n\n"
    "END FUNCTION local_ref\n"
    "PRIVATE GENERATOR FUNCTION gen(IMMUTABLE REFERENCE x: integer) "
    "RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
    "\tYIELD x\n"
    "\tBIND x + 10 TO x\n"
    "\tYIELD x\n"
    "END FUNCTION gen\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 0)\n"
    "\tIMMUTABLE REFERENCE VARIABLE alias: Counter = counter\n"
    "\tMUTABLE VALUE VARIABLE other: Counter = NEW Counter(value: 100)\n"
    "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 100:\n"
    "\t\tbump(counter)\n"
    "\t\tBIND alias.value + 1 TO alias.value\n"
    "\t\tbump_int(n)\n"
    "\t\tBIND i + 1 TO i\n"
    "\tEND\n"
    "\tprint(counter.value)\n"
    "\tprint(n)\n"
    "\tprint(alias IDENTICAL TO counter)\n"
    "\tprint(alias NOT IDENTICAL TO other)\n"
    "\tprint(alias IDENTICAL TO other)\n"
    "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
    "\tIMMUTABLE REFERENCE VARIABLE first: integer = xs AT 0\n"
    "\tBIND 10 TO xs AT 0\n"
    "\tprint(first)\n"
    "\tBIND first + 1 TO first\n"
    "\tprint(xs AT 0)\n"
    "\tFOR IMMUTABLE REFERENCE item: integer IN xs:\n"
    "\t\tBIND item + 10 TO item\n"
    "\tEND\n"
    "\tprint(xs AT 0 + xs AT 2)\n"
    "\tMUTABLE VALUE VARIABLE s: string = \"a\"\n"
    "\tIMMUTABLE REFERENCE VARIABLE s_alias: string = s\n"
    "\tBIND s_alias + \"b\" TO s_alias\n"
    "\tprint(s)\n"
    "\tIMMUTABLE REFERENCE VARIABLE escaped: integer = local_ref()\n"
    "\tBIND escaped + 1 TO escaped\n"
    "\tprint(escaped)\n"
    "\tIMMUTABLE VALUE VARIABLE copy: integer = local_ref()\n"
    "\tprint(copy)\n"
    "\tMUTABLE VALUE VARIABLE tail: Node = NEW Node(value: 2, next: None)\n"
    "\tMUTABLE VALUE VARIABLE head: Node = "
    "NEW Node(value: 1, next: Some(tail))\n"
    "\tMUTABLE VALUE VARIABLE spare: Node = NEW Node(value: 3)\n"
    "\tBIND spare.next TO head.next\n"
    "\tprint(head.next IDENTICAL TO spare.next)\n"
    "\tBIND Some(NEW Node(value: 9, next: None)) TO spare.next\n"
    "\tMATCH head.next:\n"
    "\t\tCASE Some(IMMUTABLE VALUE node):\n"
    "\t\t\tprint(node.value)\n"
    "\t\tEND\n"
    "\t\tCASE None:\n"
    "\t\t\tprint(\"still none\")\n"
    "\t\tEND\n"
    "\tEND\n"
    "\tFOR IMMUTABLE VALUE v: integer IN gen(n):\n"
    "\t\tprint(v)\n"
    "\tEND\n"
    "\tprint(n)\n"
    "END FUNCTION main\n";

void test_regression_183_jit_general_reference(void) {
    RunResult jit = run_source_options(REFERENCE_SOURCE, 1, 1);
    RunResult vm = run_source_options(REFERENCE_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "200\n100\ntrue\ntrue\nfalse\n10\n11\n34\nab\n42\n41\n"
        "true\nstill none\n100\n110\n110\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    /* Main and gen compile; bump, bump_int, and local_ref are
       small leaves inlined into main (regression 185), so they
       neither compile nor count native calls. Before reference
       support every one of them declined and ran on the VM. */
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 2,
                             "reference functions did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 2);
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif

    /* A reference path load out of bounds reports the shared
       handler diagnostic from native code, byte for byte as
       the VM reports it. */
    {
        const char *source =
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY 1, 2, 3 END\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 3:\n"
            "\t\tIMMUTABLE REFERENCE VARIABLE bad: integer = xs AT 5\n"
            "\t\tprint(bad)\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "END FUNCTION main\n";
        RunResult bad_jit = run_source_options(source, 1, 1);
        RunResult bad_vm = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT(1, bad_jit.status);
        TEST_ASSERT_EQUAL_STRING("", bad_jit.output);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(bad_jit.diagnostics, "out of bounds"),
            bad_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(bad_vm.diagnostics,
                                 bad_jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE(bad_jit.stats.jit_compiled >= 1);
#endif
    }

    /* A cycle through a promoted element reference cell is
       collected after a native main drops it: the reference
       cell in the native frame is an owned root, and trial
       deletion traverses it exactly as on the VM. */
    {
        size_t baseline = freya_runtime_live_objects();
        size_t collected_before =
            freya_gc_cycle_objects_collected();
        RunResult cycle = run_source_options(
            "PRIVATE STRUCTURE Node:\n"
            "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Node\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = "
            "ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 7) END AS SHARED ARRAY OF Node\n"
            "\tIMMUTABLE REFERENCE VARIABLE alias: Node = nodes AT 0\n"
            "\tBIND nodes TO alias.items\n"
            "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
            "\tWHILE i LESS THAN 3:\n"
            "\t\tBIND alias.value + 1 TO alias.value\n"
            "\t\tBIND i + 1 TO i\n"
            "\tEND\n"
            "\tprint(nodes AT 0.items AT 0.value)\n"
            "\tprint(alias IDENTICAL TO nodes AT 0)\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, cycle.status,
                                      cycle.diagnostics);
        TEST_ASSERT_EQUAL_STRING("10\ntrue\n", cycle.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE(cycle.stats.jit_compiled >= 1);
#endif
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "reference cycle leaked after native main");
        TEST_ASSERT_TRUE(freya_gc_cycle_objects_collected() >
                         collected_before);
    }
}
