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
        "private function helper() returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..100000:\n"
        "\t\ttotal += i % 7\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "299995\n");
    expect_osr(
        "private function helper() returns float:\n"
        "\tmutable variable total: float = 0.0\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 10000 and total < 100000.0:\n"
        "\t\ttotal += 0.5\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "5000\n");
    expect_osr(
        "private function helper() returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..200:\n"
        "\t\tfor j: integer in 0..200:\n"
        "\t\t\ttotal += (i + j) % 3\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "40000\n");

    /* General path: heap locals (array, string, map, enum,
       struct) live across the transfer. */
    expect_osr(
        "private enumeration Shape:\n"
        "\tCircle(integer)\n"
        "\tSquare(integer)\n"
        "end\n"
        "private structure Bag:\n"
        "\tpublic field name: string\n"
        "\tpublic field count: integer\n"
        "end\n"
        "private function helper() returns integer:\n"
        "\tmutable variable bag: Bag = new Bag(name: \"\", count: 0)\n"
        "\tmutable variable items: integer[] = []\n"
        "\tmutable variable counts: Map<string, integer> = Map<string, integer> { \"k\": 0 }\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..20000:\n"
        "\t\tvariable shape: Shape = i % 2 == 0 ? Shape::Circle(i % 5) : Shape::Square(i % 3)\n"
        "\t\ttotal += match shape { case Circle(r) => r, case Square(s) => s }\n"
        "\t\titems.push(i % 13)\n"
        "\t\tif len(items) > 64:\n"
        "\t\t\ttotal += items[0]\n"
        "\t\t\titems.remove(0)\n"
        "\t\tend\n"
        "\t\tbag.name += \"x\"\n"
        "\t\tbag.count += 1\n"
        "\t\tif len(bag.name) > 128:\n"
        "\t\t\ttotal += len(bag.name)\n"
        "\t\t\tbag.name = \"\"\n"
        "\t\tend\n"
        "\t\tcounts.insert(\"k\", i)\n"
        "\tend\n"
        "\treturn total + len(items) + counts.get(\"k\").value_or(0) + bag.count\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "209653\n");

    /* A variable-self method whose loop tiers up still writes the
       mutated receiver back on return. */
    expect_osr(
        "private structure Counter:\n"
        "\tpublic field current: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function advance_many(mutable variable self: Counter, n: integer) returns integer:\n"
        "\t\tfor i: integer in 0..n:\n"
        "\t\t\tself.current += 1\n"
        "\t\tend\n"
        "\t\treturn self.current\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable counter: Counter = new Counter(current: 0)\n"
        "\tprint(counter.advance_many(50000))\n"
        "\tprint(counter.current)\n"
        "end\n",
        "50000\n50000\n");

    /* Errors after the tier-up report the same span and message
       as the VM, on both paths. The faulting iteration is well
       past the back-edge threshold. */
    expect_osr_error(
        "private function helper() returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..1000:\n"
        "\t\ttotal += 10 / (100 - i)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "division by zero");
    expect_osr_error(
        "private function helper() returns integer:\n"
        "\tmutable variable xs: integer[] = [1, 2, 3]\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..1000:\n"
        "\t\ttotal += xs[(i / 50) % 4]\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper())\n"
        "end\n",
        "out of bounds");

    /* The shared recursion limit still applies when the looping
       frame tiers up and then recurses natively. */
    expect_osr_error(
        "private function helper(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..100:\n"
        "\t\ttotal += i\n"
        "\tend\n"
        "\treturn total + helper(n + 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(helper(0))\n"
        "end\n",
        "recursion limit");

    /* Aggressive collection through a general-path tier-up:
       reachable cycles in the transferred frame survive, dropped
       cycles are reclaimed, and the live-object count returns to
       baseline. */
    {
        const char *source =
            "private structure Node:\n"
            "\tpublic field items: Node[]\n"
            "\tpublic field value: integer\n"
            "end\n"
            "private function helper() returns integer:\n"
            "\tmutable variable keep: Node[] = [new Node(items: [], value: 7)]\n"
            "\tkeep[0].items = keep\n"
            "\tmutable variable total: integer = 0\n"
            "\tfor i: integer in 0..5000:\n"
            "\t\tmutable variable nodes: Node[] = [new Node(items: [], value: i)]\n"
            "\t\tnodes[0].items = nodes\n"
            "\t\ttotal += nodes[0].items[0].value\n"
            "\tend\n"
            "\treturn total + keep[0].items[0].value\n"
            "end\n"
            "private function main() returns void:\n"
            "\tprint(helper())\n"
            "end\n";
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
