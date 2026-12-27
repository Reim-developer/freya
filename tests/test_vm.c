#include "freya/compiler.h"
#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "test_util.h"
#include "freya/vm.h"

void setUp(void) {}
void tearDown(void) {}

static void test_fib_recursion(void) {
    expect_output(
        "private function fib(n: integer) returns integer:\n"
        "\tif n < 2:\n"
        "\t\treturn n\n"
        "\tend\n"
        "\treturn fib(n - 1) + fib(n - 2)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(fib(20))\n"
        "end\n",
        "6765\n");
}

static void test_loops_break_continue(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..10:\n"
        "\t\tif i == 3:\n"
        "\t\t\tcontinue\n"
        "\t\tend\n"
        "\t\tif i == 7:\n"
        "\t\t\tbreak\n"
        "\t\tend\n"
        "\t\ttotal = total + i\n"
        "\tend\n"
        "\tprint(total)\n"
        "\tmutable variable n: integer = 0\n"
        "\twhile n < 3:\n"
        "\t\tn = n + 1\n"
        "\tend\n"
        "\tprint(n)\n"
        "end\n",
        "18\n3\n");
}

static void test_arrays_and_len(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable xs: integer[] = [10, 20, 30]\n"
        "\txs[1] = 99\n"
        "\tprint(len(xs))\n"
        "\tprint(xs[0] + xs[1] + xs[2])\n"
        "\tvariable empty: string[] = []\n"
        "\tprint(len(empty))\n"
        "end\n",
        "3\n139\n0\n");
}

static void test_array_reference_semantics(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable a: integer[] = [1, 2]\n"
        "\tmutable variable b: integer[] = a\n"
        "\tb[0] = 42\n"
        "\tprint(a[0])\n"
        "end\n",
        "42\n");
}

static void test_struct_value_semantics(void) {
    expect_output(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable a: Point = new Point(x: 1, y: 2)\n"
        "\tmutable variable b: Point = a\n"
        "\tb.x = 42\n"
        "\tprint(a.x)\n"
        "\tprint(b.x + b.y)\n"
        "end\n",
        "1\n44\n");
}

static void test_strings(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable s: string = \"fre\" + \"ya\"\n"
        "\tprint(s)\n"
        "\tprint(len(s))\n"
        "\tprint(s == \"freya\")\n"
        "\tprint(\"abc\" < \"abd\")\n"
        "end\n",
        "freya\n5\ntrue\ntrue\n");
}

static void test_float_and_conversion(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tprint(1.5 + 2.25)\n"
        "\tprint(float(3))\n"
        "\tprint(integer(3.99))\n"
        "\tprint(integer(-3.99))\n"
        "end\n",
        "3.75\n3\n3\n-3\n");
}

static void test_integer_division_and_modulo(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tprint(7 / 2)\n"
        "\tprint(-7 / 2)\n"
        "\tprint(7 % 3)\n"
        "\tprint(-7 % 3)\n"
        "end\n",
        "3\n-3\n1\n-1\n");
}

static void test_short_circuit(void) {
    expect_output(
        "private function boom() returns boolean:\n"
        "\tprint(\"boom\")\n"
        "\treturn true\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(false and boom())\n"
        "\tprint(true or boom())\n"
        "end\n",
        "false\ntrue\n");
}

static void test_elif_else(void) {
    expect_output(
        "private function grade(n: integer) returns string:\n"
        "\tif n >= 90:\n"
        "\t\treturn \"A\"\n"
        "\telse if n >= 50:\n"
        "\t\treturn \"B\"\n"
        "\telse:\n"
        "\t\treturn \"C\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(grade(95))\n"
        "\tprint(grade(50))\n"
        "\tprint(grade(10))\n"
        "end\n",
        "A\nB\nC\n");
}

static void test_main_integer_exit_status(void) {
    RunResult result = run_source(
        "private function main() returns integer:\n"
        "\treturn 7\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(7, result.status);
}

static void test_division_by_zero(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tprint(1 / 0)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "division by zero"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "test.frey:2:"));
}

static void test_index_out_of_bounds(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable xs: integer[] = [1, 2]\n"
        "\tprint(xs[5])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of bounds"));
}

static void test_recursion_limit(void) {
    RunResult result = run_source(
        "private function f(n: integer) returns integer:\n"
        "\treturn f(n + 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(0))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "recursion limit"));
}

static void test_integer_overflow(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable big: integer = 9223372036854775807\n"
        "\tprint(big + 1)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "integer overflow"));
}

static void test_nested_loops_break_continue(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..5:\n"
        "\t\tfor j: integer in 0..5:\n"
        "\t\t\tif j == 2:\n"
        "\t\t\t\tcontinue\n"
        "\t\t\tend\n"
        "\t\t\tif i == 3 and j == 4:\n"
        "\t\t\t\tbreak\n"
        "\t\t\tend\n"
        "\t\t\ttotal = total + 1\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(total)\n"
        "\tmutable variable n: integer = 0\n"
        "\twhile n < 10:\n"
        "\t\tn = n + 1\n"
        "\t\tif n % 2 == 0:\n"
        "\t\t\tcontinue\n"
        "\t\tend\n"
        "\t\tif n > 7:\n"
        "\t\t\tbreak\n"
        "\t\tend\n"
        "\t\ttotal = total + n\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "19\n35\n");
}

static void test_assignment_paths(void) {
    expect_output(
        "private structure Inner:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private structure Outer:\n"
        "\tpublic field items: Inner[]\n"
        "\tpublic field name: string\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable outer: Outer = new Outer( items: [new Inner(value: 1),"
        " new Inner(value: 2)], name: \"a\" )\n"
        "\touter.items[1].value = 42\n"
        "\touter.name = \"b\" + \"c\"\n"
        "\tmutable variable grid: integer[][] = [[1, 2], [3, 4]]\n"
        "\tgrid[1][0] = 99\n"
        "\tprint(outer.items[0].value + outer.items[1].value)\n"
        "\tprint(outer.name)\n"
        "\tprint(grid[0][1] + grid[1][0])\n"
        "end\n",
        "43\nbc\n101\n");
}

static void test_evaluation_order_preserved(void) {
    /* Assignment evaluates the value before index expressions, and
       construction fields in source order. */
    expect_output(
        "private structure Duo:\n"
        "\tpublic field a: integer\n"
        "\tpublic field b: integer\n"
        "end\n"
        "private function trace(n: integer) returns integer:\n"
        "\tprint(n)\n"
        "\treturn n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable xs: integer[] = [0, 0]\n"
        "\txs[trace(1)] = trace(2)\n"
        "\tvariable pair: Duo = new Duo(b: trace(3), a: trace(4))\n"
        "\tprint(xs[1] + pair.a + pair.b)\n"
        "end\n",
        "2\n1\n3\n4\n9\n");
}

static void test_shadowing_and_slot_reuse(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tmutable variable x: integer = 1\n"
        "\tif true:\n"
        "\t\tshadow variable x: string = \"inner\"\n"
        "\t\tprint(x)\n"
        "\tend\n"
        "\tif true:\n"
        "\t\tvariable y: string[] = [\"a\", \"b\"]\n"
        "\t\tprint(y[1])\n"
        "\tend\n"
        "\tprint(x)\n"
        "end\n",
        "inner\nb\n1\n");
}

static void test_error_location_from_line_table(void) {
    RunResult result = run_source(
        "private function boom(xs: integer[]) returns integer:\n"
        "\treturn xs[10]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom([1, 2]))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "test.frey:2:"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of bounds"));
}

static void test_disasm_golden(void) {
    const char *source =
        "private function main() returns void:\n"
        "\tprint(1 + 2)\n"
        "end\n";
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    FILE *capture;
    char output[2048];
    size_t got;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_FALSE(freya_diag_has_errors(&diags));
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    capture = tmpfile();
    freya_disasm(compiled, capture);
    fflush(capture);
    rewind(capture);
    got = fread(output, 1, sizeof output - 1, capture);
    output[got] = '\0';
    fclose(capture);
    TEST_ASSERT_EQUAL_STRING(
        "function main/0 locals=0:\n"
        "  0000 CONST                0 ; 1 ; line 2\n"
        "  0003 CONST                1 ; 2 ; line 2\n"
        "  0006 ADD_INTEGER          ; line 2\n"
        "  0007 CALL_BUILTIN         print/1 ; line 2\n"
        "  0010 POP                  ; line 2\n"
        "  0011 VOID                 ; line 1\n"
        "  0012 RETURN               ; line 1\n",
        output);
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
}

static void test_gc_aggressive_collection_under_vm(void) {
    /* Collect on every possible root while VM stack temporaries hold
       the only references into a live cycle. */
    size_t previous = freya_gc_set_root_threshold(1);
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function total(nodes: Node[]) returns integer:\n"
        "\treturn nodes[0].value + nodes[0].items[0].value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable keep: Node[] = [new Node(items: [], value: 5)]\n"
        "\tkeep[0].items = keep\n"
        "\tprint(total(keep) + total([keep][0]))\n"
        "end\n");
    freya_gc_set_root_threshold(previous);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("20\n", result.output);
    TEST_ASSERT_EQUAL_UINT(baseline, freya_runtime_live_objects());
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
    RUN_TEST(test_integer_division_and_modulo);
    RUN_TEST(test_short_circuit);
    RUN_TEST(test_elif_else);
    RUN_TEST(test_main_integer_exit_status);
    RUN_TEST(test_division_by_zero);
    RUN_TEST(test_index_out_of_bounds);
    RUN_TEST(test_recursion_limit);
    RUN_TEST(test_integer_overflow);
    RUN_TEST(test_nested_loops_break_continue);
    RUN_TEST(test_assignment_paths);
    RUN_TEST(test_evaluation_order_preserved);
    RUN_TEST(test_shadowing_and_slot_reuse);
    RUN_TEST(test_error_location_from_line_table);
    RUN_TEST(test_disasm_golden);
    RUN_TEST(test_gc_aggressive_collection_under_vm);
    return UNITY_END();
}
