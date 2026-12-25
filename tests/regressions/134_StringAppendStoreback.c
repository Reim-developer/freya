#include "freya/value.h"
#include "unity.h"
#include "../test_util.h"

/* Regression: s += chunk was quadratic under the JIT and the
   C++ codegen while linear on the VM (audit 2026-12-25, P1:
   80k appends, VM 55 ms, JIT 12.9 s, C++ 12.7 s). The VM
   CONCAT store-back peek drops the local's reference when the
   left string's only owners are that local (or its cell) and
   the operand temporary, so the append grows in place; the
   JIT general CONCAT and generated C++ had no equivalent and
   copied the whole string per append. The JIT now routes a
   CONCAT directly followed by STORE_LOCAL through a helper
   applying the same refcount-2 same-slot check on both
   architectures, and codegen emits an in-place append for
   compound string assignment. Aliasing must still copy: a
   second variable, a snapshot held across the loop, a capture
   reading the cell, self-append s += s, and a right side that
   mutates the target through a capture all keep their exact
   values, on the VM and the JIT alike. The allocation count
   is the teeth: 20000 JIT appends allocate geometrically,
   where copying per append allocated per iteration. */
void test_regression_134_string_append_storeback(void) {
    const char *source =
        "private function boom() -> Result<string, string>:\n"
        "\treturn Err(\"nope\")\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var s: string = \"a\"\n"
        "\tvar alias: string = s\n"
        "\ts += \"b\"\n"
        "\tprint(alias)\n"
        "\tprint(s)\n"
        "\ts += s\n"
        "\tprint(s)\n"
        "\tmutable var held: string = \"x\"\n"
        "\tvar snapshot: string = held\n"
        "\tmutable var i: int = 0\n"
        "\twhile i < 3:\n"
        "\t\theld += \"y\"\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(snapshot)\n"
        "\tprint(held)\n"
        "\tmutable var cell: string = \"c\"\n"
        "\tvar read_cell: Function() -> string = anonymous "
        "function [capture cell] () -> string => cell\n"
        "\tcell += \"d\"\n"
        "\tprint(read_cell())\n"
        "\tmutable var m: string = \"a\"\n"
        "\tvar poke: Function() -> string = anonymous function "
        "[capture m] () -> string:\n"
        "\t\tm += \"X\"\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "\tm += poke()\n"
        "\tprint(m)\n"
        "\tmutable var t: string = \"a\"\n"
        "\tvar poke2: Function() -> string = anonymous function "
        "[capture t] () -> string:\n"
        "\t\tt += \"X\"\n"
        "\t\treturn \"b\"\n"
        "\tend\n"
        "\tt = t + poke2()\n"
        "\tprint(t)\n"
        "\tmutable var e: string = \"keep\"\n"
        "\tvar outcome: Result<string, string> = boom()\n"
        "\tmatch outcome:\n"
        "\t\tOk(value):\n"
        "\t\t\te += value\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(e)\n"
        "\tmutable var arr: string[] = [\"p\"]\n"
        "\tarr[0] += \"q\"\n"
        "\tprint(arr[0])\n"
        "end\n";
    const char *expected =
        "a\nab\nabab\nx\nxyyy\ncd\naXb\nab\nnope\nkeep\npq\n";
    const char *growth =
        "private function main() -> void:\n"
        "\tmutable var text: string = \"\"\n"
        "\tmutable var i: int = 0\n"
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
