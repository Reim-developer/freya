#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: s += chunk was quadratic under the JIT while
   linear on the VM (audit 2026-12-25, P1: 80k appends, VM
   55 ms, JIT 12.9 s). The VM
   CONCAT store-back peek drops the local's reference when the
   left string's only owners are that local (or its cell) and
   the operand temporary, so the append grows in place; the
   JIT general CONCAT had no equivalent and copied the whole
   string per append. The JIT now routes a CONCAT directly
   followed by STORE_LOCAL through a helper applying the
   same refcount-2 same-slot check on both architectures.
   Aliasing must still copy: a
   second variable, a snapshot held across the loop, a capture
   reading the cell, self-append s += s, and a right side that
   mutates the target through a capture all keep their exact
   values, on the VM and the JIT alike. The allocation count
   is the teeth: 20000 JIT appends allocate geometrically,
   where copying per append allocated per iteration. */
void test_regression_134_string_append_storeback(void) {
    const char *source =
        "private function boom() returns Result<string, string>:\n"
        "\treturn Failure(\"nope\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable s: string = \"a\"\n"
        "\tvariable alias: string = s\n"
        "\ts += \"b\"\n"
        "\tprint(alias)\n"
        "\tprint(s)\n"
        "\ts += s\n"
        "\tprint(s)\n"
        "\tmutable variable held: string = \"x\"\n"
        "\tvariable snapshot: string = held\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 3:\n"
        "\t\theld += \"y\"\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(snapshot)\n"
        "\tprint(held)\n"
        "\tmutable variable cell: string = \"c\"\n"
        "\tvariable read_cell: Function() returns string = anonymous "
        "function [capture cell] () returns string => cell\n"
        "\tcell += \"d\"\n"
        "\tprint(read_cell())\n"
        "\tmutable variable m: string = \"a\"\n"
        "\tvariable poke: Function() returns string = anonymous function "
        "[capture m] () returns string:\n"
        "\t\tm += \"X\"\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "\tm += poke()\n"
        "\tprint(m)\n"
        "\tmutable variable t: string = \"a\"\n"
        "\tvariable poke2: Function() returns string = anonymous function "
        "[capture t] () returns string:\n"
        "\t\tt += \"X\"\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "\tt = t + poke2()\n"
        "\tprint(t)\n"
        "\tmutable variable e: string = \"keep\"\n"
        "\tvariable outcome: Result<string, string> = boom()\n"
        "\tmatch outcome:\n"
        "\t\tcase Success(value):\n"
        "\t\t\te += value\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(e)\n"
        "\tmutable variable arr: string[] = [\"p\"]\n"
        "\tarr[0] += \"q\"\n"
        "\tprint(arr[0])\n"
        "end\n";
    const char *expected =
        "a\nab\nabab\nx\nxyyy\ncd\naXb\nab\nnope\nkeep\npq\n";
    const char *growth =
        "private function main() returns void:\n"
        "\tmutable variable text: string = \"\"\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 20000:\n"
        "\t\ttext += \"0123456789\"\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(text.byte_len())\n"
        "end\n";
    RunResult plain = run_source_options(source, 0, 1);
    RunResult jit = run_source_options(source, 1, 1);
    size_t baseline;
    size_t allocations_before;
    size_t jit_allocations;
    RunResult grown;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status,
                                  plain.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, plain.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    baseline = freya_runtime_live_objects();
    allocations_before = freya_runtime_total_allocations();
    grown = run_source_options(growth, 1, 1);
    jit_allocations =
        freya_runtime_total_allocations() - allocations_before;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, grown.status,
                                  grown.diagnostics);
    TEST_ASSERT_EQUAL_STRING("200000\n", grown.output);
    /* Geometric growth: dozens of allocations. Copying per
       append was one fresh string per iteration, over 20000. */
    TEST_ASSERT_TRUE_MESSAGE(
        jit_allocations < 500,
        "JIT string append allocates per iteration");
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "string append growth leaked");
}
