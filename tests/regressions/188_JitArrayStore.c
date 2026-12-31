#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a one-step array element store on the general
   JIT path called the shared store_path helper for every
   element, so a hot fill loop paid helper entry, stack-count
   synchronization, and the path walk per store while the
   matching element load was already inline. The general
   emitters now check the root and index kinds and the bounds
   inline on x86-64 and ARM64, borrow the root array from its
   local (no refcount is touched), and store the value below
   the index operand, writing through a reference or capture
   cell in the element unless the store is raw. A heap old
   value still releases through the store helper after the
   new value is in place, so a synchronous collection cannot
   subtract the heap edge twice; any failed check leaves both
   operands for the shared handler and its exact diagnostic.
   The cases below lock the semantics the inline sequence
   must not break: scalar and heap overwrites, self-assignment,
   a shared alias observing element assignment, a reference element
   and a reference root, a captured root, a self-cycle
   overwrite, compound assignment, evaluation order, an
   inlined leaf storing through its parameter, on-stack
   replacement into a storing loop, and bounds errors in both
   directions, all byte-identical between JIT and VM. */

static const char *STORE_SOURCE =
    "PRIVATE STRUCTURE Point:\n"
    "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "END STRUCTURE Point\n"
    "PRIVATE STRUCTURE Node:\n"
    "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
    "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
    "END STRUCTURE Node\n"
    "PRIVATE FUNCTION set_at(MUTABLE VALUE xs: "
    "SHARED ARRAY OF integer, IMMUTABLE VALUE i: integer, IMMUTABLE VALUE v: integer) "
    "RETURNS IMMUTABLE VALUE void:\n"
    "\tBIND v TO xs AT i\n"
    "END FUNCTION set_at\n"
    "PRIVATE FUNCTION swap(IMMUTABLE REFERENCE xs: ARRAY OF integer) "
    "RETURNS IMMUTABLE VALUE integer:\n"
    "\tBIND ARRAY 100, 200 END TO xs\n"
    "\tRETURN 7\n"
    "END FUNCTION swap\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = "
    "ARRAY 0, 0, 0, 0 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE alias: SHARED ARRAY OF integer = xs\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
    "\t\tset_at(xs, i % 4, i)\n"
    "\t\tBIND xs AT (i % 4) + 1 TO xs AT (i % 4)\n"
    "\tEND\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..4:\n"
    "\t\tBIND total + alias AT i TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tIMMUTABLE REFERENCE VARIABLE element: integer = xs AT 1\n"
    "\tBIND 99 TO xs AT 1\n"
    "\tprint(element)\n"
    "\tBIND 100 TO element\n"
    "\tprint(xs AT 1)\n"
    "\tIMMUTABLE REFERENCE VARIABLE root_alias: SHARED ARRAY OF integer = xs\n"
    "\tBIND 55 TO root_alias AT 2\n"
    "\tprint(xs AT 2)\n"
    "\tIMMUTABLE VALUE VARIABLE read_first: Function() RETURNS IMMUTABLE VALUE integer = "
    "ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE xs () RETURNS IMMUTABLE VALUE integer THEN "
    "xs AT 0\n"
    "\tBIND 42 TO xs AT 0\n"
    "\tprint(read_first())\n"
    "\tMUTABLE VALUE VARIABLE words: ARRAY OF string = "
    "ARRAY \"a\", \"b\" END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
    "\t\tBIND \"w{i}\" TO words AT (i % 2)\n"
    "\tEND\n"
    "\tprint(words AT 0)\n"
    "\tprint(words AT 1)\n"
    "\tBIND words AT 0 TO words AT 0\n"
    "\tprint(words AT 0)\n"
    "\tMUTABLE VALUE VARIABLE points: ARRAY OF Point = "
    "ARRAY NEW Point(x: 1, name: \"p\") END\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
    "\t\tBIND NEW Point(x: i, name: \"q{i}\") TO points AT 0\n"
    "\tEND\n"
    "\tprint((points AT 0).x)\n"
    "\tprint((points AT 0).name)\n"
    "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = "
    "ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 1) END AS SHARED ARRAY OF Node\n"
    "\tBIND nodes TO (nodes AT 0).items\n"
    "\tprint(len((nodes AT 0).items))\n"
    "\tBIND NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 9) TO nodes AT 0\n"
    "\tprint((nodes AT 0).value)\n"
    "\tMUTABLE VALUE VARIABLE order: ARRAY OF integer = "
    "ARRAY 1, 2 END\n"
    "\tBIND 99 TO order AT (order AT 0)\n"
    "\tprint(order AT 0)\n"
    "\tprint(order AT 1)\n"
    "\tBIND swap(order) TO order AT 0\n"
    "\tprint(order AT 0)\n"
    "\tprint(order AT 1)\n"
    "END FUNCTION main\n";

static const char *OSR_SOURCE =
    "PRIVATE FUNCTION fill() RETURNS IMMUTABLE VALUE integer:\n"
    "\tMUTABLE VALUE VARIABLE xs: SHARED ARRAY OF integer = "
    "ARRAY 0, 0, 0, 0 END AS SHARED ARRAY OF integer\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 1000:\n"
    "\t\tBIND i TO xs AT (i % 4)\n"
    "\t\tBIND i + 1 TO i\n"
    "END\n"
    "\tRETURN xs AT 0 + xs AT 1 + xs AT 2 + xs AT 3\n"
    "END FUNCTION fill\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(fill())\n"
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

void test_regression_188_jit_array_store(void) {
    RunResult jit = run_source_options(STORE_SOURCE, 1, 1);
    RunResult vm = run_source_options(STORE_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "3994\n99\n100\n55\n42\nw98\nw99\nw98\n99\nq99\n"
        "1\n9\n1\n99\n7\n200\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "array store function did not "
                             "compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif

    /* On-stack replacement tiers a storing loop up mid-call;
       the transferred frame stores through the same inline
       sequence. */
    {
        RunResult osr_jit = run_source_options(OSR_SOURCE, 1, 32);
        RunResult osr_vm = run_source_options(OSR_SOURCE, 0, 32);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, osr_jit.status,
                                      osr_jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("3990\n", osr_jit.output);
        TEST_ASSERT_EQUAL_STRING(osr_vm.output, osr_jit.output);
        TEST_ASSERT_EQUAL_STRING(osr_vm.diagnostics,
                                 osr_jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(
            osr_jit.stats.jit_compiled >= 1,
            "storing loop never tiered up");
#endif
    }

    /* Bounds errors keep the exact diagnostic in both
       directions, after a hot storing loop has compiled. */
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 10, 20 END\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tBIND i TO xs AT (i % 2)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE bad: integer = 5\n"
        "\tBIND 1 TO xs AT bad\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n",
        1);
    assert_same_as_vm(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
        "ARRAY 10, 20 END\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tBIND i TO xs AT (i % 2)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE bad: integer = 0 - 1\n"
        "\tBIND 1 TO xs AT bad\n"
        "\tprint(xs AT 0)\n"
        "END FUNCTION main\n",
        1);
    {
        RunResult bounds = run_source_options(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = "
            "ARRAY 10, 20 END\n"
            "\tMUTABLE VALUE VARIABLE bad: integer = 0 - 1\n"
            "\tBIND 1 TO xs AT bad\n"
            "END FUNCTION main\n",
            1, 1);
        TEST_ASSERT_NOT_NULL(strstr(
            bounds.diagnostics,
            "array index -1 is out of bounds for length 2"));
    }
}
