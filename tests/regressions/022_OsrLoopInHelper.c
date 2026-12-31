#include "unity.h"
#include "../test_util.h"

#include "freya/gc.h"
#include "freya/value.h"

/* Regression: a hot loop in a helper function called once never
   reached the JIT call-count threshold, so the whole loop ran on
   the bytecode VM even though the same loop in main compiled
   eagerly. A taken loop back edge now counts toward the same
   threshold, and at the threshold the running frame tiers up
   mid-execution (on-stack replacement): locals and operand stack
   transfer into native code at the loop head, on both the scalar
   and general paths. In every program below main has no loop and
   each helper is called once, so at the default threshold a
   compiled function can only have come from the back edge.
   Output, diagnostics (including error spans after the tier-up),
   the recursion limit, variable-self writeback, and the live-object
   count under aggressive collection agree with --no-jit. */

static void expect_osr(const char *source, const char *output) {
    RunResult jit =
        run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
    TEST_ASSERT_EQUAL_INT(plain.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "loop in helper did not tier up");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#endif
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_calls);
}

static void expect_osr_error(const char *source, const char *needle) {
    RunResult jit =
        run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
    RunResult plain = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, needle));
    TEST_ASSERT_EQUAL_INT(plain.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "loop in helper did not tier up");
#endif
}

void test_regression_022_osr_loop_in_helper(void) {
    /* Scalar path: integer and float locals, nested loops, and a
       while loop with a short-circuit condition. */
    expect_osr(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100000:\n"
        "\t\tBIND total + (i % 7) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "299995\n");
    expect_osr(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE float:\n"
        "\tMUTABLE VALUE VARIABLE total: float = 0.0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 10000 AND total LESS THAN 100000.0:\n"
        "\t\tBIND total + 0.5 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "5000\n");
    expect_osr(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200:\n"
        "\t\tFOR IMMUTABLE VALUE j: integer IN 0..200:\n"
        "\t\t\tBIND total + ((i + j) % 3) TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "40000\n");

    /* General path: heap locals (array, string, map, enum,
       struct) live across the transfer. */
    expect_osr(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(integer)\n"
        "\tSquare(integer)\n"
        "END ENUMERATION Shape\n"
        "PRIVATE STRUCTURE Bag:\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "\tPUBLIC MUTABLE VALUE FIELD count: integer\n"
        "END STRUCTURE Bag\n"
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE bag: Bag = NEW Bag(name: EMPTY STRING, count: 0)\n"
        "\tMUTABLE VALUE VARIABLE items: ARRAY OF integer = ARRAY END\n"
        "\tMUTABLE VALUE VARIABLE counts: Map OF string TO integer = Map OF string TO integer { \"k\": 0 }\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..20000:\n"
        "\t\tIMMUTABLE VALUE VARIABLE shape: Shape = CHOOSE Shape::Circle(i % 5) WHEN i % 2 EQUAL 0 OTHERWISE Shape::Square(i % 3)\n"
        "\t\tBIND total + (MATCH shape { CASE Circle(IMMUTABLE VALUE r) THEN r, CASE Square(IMMUTABLE VALUE s) THEN s }) TO total\n"
        "\t\titems.push(i % 13)\n"
        "\t\tIF len(items) GREATER THAN 64:\n"
        "\t\t\tBIND total + items AT 0 TO total\n"
        "\t\t\titems.remove(0)\n"
        "\t\tEND\n"
        "\t\tBIND bag.name + \"x\" TO bag.name\n"
        "\t\tBIND bag.count + 1 TO bag.count\n"
        "\t\tIF len(bag.name) GREATER THAN 128:\n"
        "\t\t\tBIND total + len(bag.name) TO total\n"
        "\t\t\tBIND EMPTY STRING TO bag.name\n"
        "\t\tEND\n"
        "\t\tcounts.insert(\"k\", i)\n"
        "\tEND\n"
        "\tRETURN total + len(items) + counts.get(\"k\").value_or(0) + bag.count\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "209653\n");

    /* A variable-self method whose loop tiers up still writes the
       mutated receiver back on return. */
    expect_osr(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION advance_many(MUTABLE VALUE SELF: Counter, IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\t\tBIND SELF.current + 1 TO SELF.current\n"
        "\t\tEND\n"
        "\t\tRETURN SELF.current\n"
        "\tEND FUNCTION advance_many\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(current: 0)\n"
        "\tprint(counter.advance_many(50000))\n"
        "\tprint(counter.current)\n"
        "END FUNCTION main\n",
        "50000\n50000\n");

    /* Errors after the tier-up report the same span and message
       as the VM, on both paths. The faulting iteration is well
       past the back-edge threshold. */
    expect_osr_error(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
        "\t\tBIND total + (10 / (100 - i)) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "division by zero");
    expect_osr_error(
        "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
        "\t\tBIND total + (xs AT ((i / 50) % 4)) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper())\n"
        "END FUNCTION main\n",
        "out of bounds");

    /* The shared recursion limit still applies when the looping
       frame tiers up and then recurses natively. */
    expect_osr_error(
        "PRIVATE FUNCTION helper(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tRETURN total + helper(n + 1)\n"
        "END FUNCTION helper\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(helper(0))\n"
        "END FUNCTION main\n",
        "recursion limit");

    /* Aggressive collection through a general-path tier-up:
       reachable cycles in the transferred frame survive, dropped
       cycles are reclaimed, and the live-object count returns to
       baseline. */
    {
        const char *source =
            "PRIVATE STRUCTURE Node:\n"
            "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Node\n"
            "PRIVATE FUNCTION helper() RETURNS IMMUTABLE VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE keep: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 7) END AS SHARED ARRAY OF Node\n"
            "\tBIND keep TO keep AT 0.items\n"
            "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
            "\tFOR IMMUTABLE VALUE i: integer IN 0..5000:\n"
            "\t\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
            "\t\tBIND nodes TO nodes AT 0.items\n"
            "\t\tBIND total + nodes AT 0.items AT 0.value TO total\n"
            "\tEND\n"
            "\tRETURN total + keep AT 0.items AT 0.value\n"
            "END FUNCTION helper\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(helper())\n"
            "END FUNCTION main\n";
        size_t baseline = freya_runtime_live_objects();
        size_t previous = freya_gc_set_root_threshold(1);
        RunResult jit =
            run_source_options(source, 1, FREYA_JIT_DEFAULT_THRESHOLD);
        freya_gc_set_root_threshold(previous);
        RunResult plain = run_source_options(source, 0, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING("12497507\n", jit.output);
        TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                                 "loop in helper did not tier up");
#endif
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "heap objects leaked through OSR tier-up");
    }
}
