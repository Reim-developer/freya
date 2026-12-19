#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void test_fib_recursion(void) {
    expect_output(
        "function fib(n: int) -> int:\n"
        "\tif n < 2:\n"
        "\t\treturn n\n"
        "\tend\n"
        "\treturn fib(n - 1) + fib(n - 2)\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(fib(20))\n"
        "end\n",
        "6765\n");
}

static void test_loops_break_continue(void) {
    expect_output(
        "function main() -> void:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..10:\n"
        "\t\tif i == 3:\n"
        "\t\t\tcontinue\n"
        "\t\tend\n"
        "\t\tif i == 7:\n"
        "\t\t\tbreak\n"
        "\t\tend\n"
        "\t\ttotal = total + i\n"
        "\tend\n"
        "\tprint(total)\n"
        "\tvar n: int = 0\n"
        "\twhile n < 3:\n"
        "\t\tn = n + 1\n"
        "\tend\n"
        "\tprint(n)\n"
        "end\n",
        "18\n3\n");
}

static void test_arrays_and_len(void) {
    expect_output(
        "function main() -> void:\n"
        "\tvar xs: int[] = [10, 20, 30]\n"
        "\txs[1] = 99\n"
        "\tprint(len(xs))\n"
        "\tprint(xs[0] + xs[1] + xs[2])\n"
        "\tlet empty: string[] = []\n"
        "\tprint(len(empty))\n"
        "end\n",
        "3\n139\n0\n");
}

static void test_array_reference_semantics(void) {
    expect_output(
        "function main() -> void:\n"
        "\tvar a: int[] = [1, 2]\n"
        "\tvar b: int[] = a\n"
        "\tb[0] = 42\n"
        "\tprint(a[0])\n"
        "end\n",
        "42\n");
}

static void test_struct_value_semantics(void) {
    expect_output(
        "struct Point:\n"
        "\tx: int\n"
        "\ty: int\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar a: Point = Point { x: 1, y: 2 }\n"
        "\tvar b: Point = a\n"
        "\tb.x = 42\n"
        "\tprint(a.x)\n"
        "\tprint(b.x + b.y)\n"
        "end\n",
        "1\n44\n");
}

static void test_strings(void) {
    expect_output(
        "function main() -> void:\n"
        "\tlet s: string = \"fre\" + \"ya\"\n"
        "\tprint(s)\n"
        "\tprint(len(s))\n"
        "\tprint(s == \"freya\")\n"
        "\tprint(\"abc\" < \"abd\")\n"
        "end\n",
        "freya\n5\ntrue\ntrue\n");
}

static void test_float_and_conversion(void) {
    expect_output(
        "function main() -> void:\n"
        "\tprint(1.5 + 2.25)\n"
        "\tprint(float(3))\n"
        "\tprint(int(3.99))\n"
        "\tprint(int(-3.99))\n"
        "end\n",
        "3.75\n3\n3\n-3\n");
}

static void test_int_division_and_modulo(void) {
    expect_output(
        "function main() -> void:\n"
        "\tprint(7 / 2)\n"
        "\tprint(-7 / 2)\n"
        "\tprint(7 % 3)\n"
        "\tprint(-7 % 3)\n"
        "end\n",
        "3\n-3\n1\n-1\n");
}

static void test_short_circuit(void) {
    expect_output(
        "function boom() -> bool:\n"
        "\tprint(\"boom\")\n"
        "\treturn true\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(false and boom())\n"
        "\tprint(true or boom())\n"
        "end\n",
        "false\ntrue\n");
}

static void test_elif_else(void) {
    expect_output(
        "function grade(n: int) -> string:\n"
        "\tif n >= 90:\n"
        "\t\treturn \"A\"\n"
        "\telif n >= 50:\n"
        "\t\treturn \"B\"\n"
        "\telse:\n"
        "\t\treturn \"C\"\n"
        "\tend\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(grade(95))\n"
        "\tprint(grade(50))\n"
        "\tprint(grade(10))\n"
        "end\n",
        "A\nB\nC\n");
}

static void test_main_int_exit_status(void) {
    RunResult result = run_source(
        "function main() -> int:\n"
        "\treturn 7\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(7, result.status);
}

static void test_division_by_zero(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(1 / 0)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "division by zero"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "test.frey:2:"));
}

static void test_index_out_of_bounds(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tlet xs: int[] = [1, 2]\n"
        "\tprint(xs[5])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of bounds"));
}

static void test_recursion_limit(void) {
    RunResult result = run_source(
        "function f(n: int) -> int:\n"
        "\treturn f(n + 1)\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(f(0))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "recursion limit"));
}

static void test_integer_overflow(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tlet big: int = 9223372036854775807\n"
        "\tprint(big + 1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "integer overflow"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fib_recursion);
    RUN_TEST(test_loops_break_continue);
    RUN_TEST(test_arrays_and_len);
    RUN_TEST(test_array_reference_semantics);
    RUN_TEST(test_struct_value_semantics);
    RUN_TEST(test_strings);
    RUN_TEST(test_float_and_conversion);
    RUN_TEST(test_int_division_and_modulo);
    RUN_TEST(test_short_circuit);
    RUN_TEST(test_elif_else);
    RUN_TEST(test_main_int_exit_status);
    RUN_TEST(test_division_by_zero);
    RUN_TEST(test_index_out_of_bounds);
    RUN_TEST(test_recursion_limit);
    RUN_TEST(test_integer_overflow);
    return UNITY_END();
}
