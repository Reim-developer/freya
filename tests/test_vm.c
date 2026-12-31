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
        "PRIVATE FUNCTION fib(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n LESS THAN 2:\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "\tRETURN fib(n - 1) + fib(n - 2)\n"
        "END FUNCTION fib\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(fib(20))\n"
        "END FUNCTION main\n",
        "6765\n");
}

static void test_loops_break_continue(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..10:\n"
        "\t\tIF i EQUAL 3:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\tIF i EQUAL 7:\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tWHILE n LESS THAN 3:\n"
        "\t\tBIND n + 1 TO n\n"
        "\tEND\n"
        "\tprint(n)\n"
        "END FUNCTION main\n",
        "18\n3\n");
}

static void test_arrays_and_len(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 10, 20, 30 END\n"
        "\tBIND 99 TO xs AT 1\n"
        "\tprint(len(xs))\n"
        "\tprint(xs AT 0 + xs AT 1 + xs AT 2)\n"
        "\tIMMUTABLE VALUE VARIABLE empty: ARRAY OF string = ARRAY END\n"
        "\tprint(len(empty))\n"
        "END FUNCTION main\n",
        "3\n139\n0\n");
}

static void test_array_reference_semantics(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: SHARED ARRAY OF integer = ARRAY 1, 2 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE b: SHARED ARRAY OF integer = a\n"
        "\tBIND 42 TO b AT 0\n"
        "\tprint(a AT 0)\n"
        "END FUNCTION main\n",
        "42\n");
}

static void test_struct_value_semantics(void) {
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE a: Point = NEW Point(x: 1, y: 2)\n"
        "\tMUTABLE VALUE VARIABLE b: Point = a\n"
        "\tBIND 42 TO b.x\n"
        "\tprint(a.x)\n"
        "\tprint(b.x + b.y)\n"
        "END FUNCTION main\n",
        "1\n44\n");
}

static void test_strings(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: string = \"fre\" + \"ya\"\n"
        "\tprint(s)\n"
        "\tprint(len(s))\n"
        "\tprint(s EQUAL \"freya\")\n"
        "\tprint(\"abc\" LESS THAN \"abd\")\n"
        "END FUNCTION main\n",
        "freya\n5\ntrue\ntrue\n");
}

static void test_float_and_conversion(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1.5 + 2.25)\n"
        "\tprint((3 AS float))\n"
        "\tprint((3.99 AS integer))\n"
        "\tprint((-3.99 AS integer))\n"
        "END FUNCTION main\n",
        "3.75\n3\n3\n-3\n");
}

static void test_integer_division_and_modulo(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(7 / 2)\n"
        "\tprint(-7 / 2)\n"
        "\tprint(7 % 3)\n"
        "\tprint(-7 % 3)\n"
        "END FUNCTION main\n",
        "3\n-3\n1\n-1\n");
}

static void test_short_circuit(void) {
    expect_output(
        "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE boolean:\n"
        "\tprint(\"boom\")\n"
        "\tRETURN TRUE\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(FALSE AND boom())\n"
        "\tprint(TRUE OR boom())\n"
        "END FUNCTION main\n",
        "false\ntrue\n");
}

static void test_elif_else(void) {
    expect_output(
        "PRIVATE FUNCTION grade(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tIF n GREATER THAN OR EQUAL 90:\n"
        "\t\tRETURN \"A\"\n"
        "\tELSE IF n GREATER THAN OR EQUAL 50:\n"
        "\t\tRETURN \"B\"\n"
        "\tELSE:\n"
        "\t\tRETURN \"C\"\n"
        "\tEND\n"
        "END FUNCTION grade\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(grade(95))\n"
        "\tprint(grade(50))\n"
        "\tprint(grade(10))\n"
        "END FUNCTION main\n",
        "A\nB\nC\n");
}

static void test_main_integer_exit_status(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 7\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(7, result.status);
}

static void test_division_by_zero(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1 / 0)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "division by zero"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "TEST.frey:2:"));
}

static void test_index_out_of_bounds(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
        "\tprint(xs AT 5)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of bounds"));
}

static void test_recursion_limit(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN f(n + 1)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(0))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "recursion limit"));
}

static void test_integer_overflow(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE big: integer = 9223372036854775807\n"
        "\tprint(big + 1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "integer overflow"));
}

static void test_nested_loops_break_continue(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..5:\n"
        "\t\tFOR IMMUTABLE VALUE j: integer IN 0..5:\n"
        "\t\t\tIF j EQUAL 2:\n"
        "\t\t\t\tCONTINUE\n"
        "\t\t\tEND\n"
        "\t\t\tIF i EQUAL 3 AND j EQUAL 4:\n"
        "\t\t\t\tBREAK\n"
        "\t\t\tEND\n"
        "\t\t\tBIND total + 1 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tMUTABLE VALUE VARIABLE n: integer = 0\n"
        "\tWHILE n LESS THAN 10:\n"
        "\t\tBIND n + 1 TO n\n"
        "\t\tIF n % 2 EQUAL 0:\n"
        "\t\t\tCONTINUE\n"
        "\t\tEND\n"
        "\t\tIF n GREATER THAN 7:\n"
        "\t\t\tBREAK\n"
        "\t\tEND\n"
        "\t\tBIND total + n TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "19\n35\n");
}

static void test_assignment_paths(void) {
    expect_output(
        "PRIVATE STRUCTURE Inner:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Inner\n"
        "PRIVATE STRUCTURE Outer:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: ARRAY OF Inner\n"
        "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
        "END STRUCTURE Outer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE outer: Outer = NEW Outer( items: ARRAY NEW Inner(value: 1), NEW Inner(value: 2) END, name: \"a\" )\n"
        "\tBIND 42 TO outer.items AT 1.value\n"
        "\tBIND \"b\" + \"c\" TO outer.name\n"
        "\tMUTABLE VALUE VARIABLE grid: ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1, 2 END, ARRAY 3, 4 END END\n"
        "\tBIND 99 TO grid AT 1 AT 0\n"
        "\tprint(outer.items AT 0.value + outer.items AT 1.value)\n"
        "\tprint(outer.name)\n"
        "\tprint(grid AT 0 AT 1 + grid AT 1 AT 0)\n"
        "END FUNCTION main\n",
        "43\nbc\n101\n");
}

static void test_evaluation_order_preserved(void) {
    /* BIND evaluates target index expressions before the value,
       and construction fields in source order. */
    expect_output(
        "PRIVATE STRUCTURE Duo:\n"
        "\tPUBLIC MUTABLE VALUE FIELD a: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
        "END STRUCTURE Duo\n"
        "PRIVATE FUNCTION trace(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tprint(n)\n"
        "\tRETURN n\n"
        "END FUNCTION trace\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 0, 0 END\n"
        "\tBIND trace(2) TO xs AT trace(1)\n"
        "\tIMMUTABLE VALUE VARIABLE pair: Duo = NEW Duo(b: trace(3), a: trace(4))\n"
        "\tprint(xs AT 1 + pair.a + pair.b)\n"
        "END FUNCTION main\n",
        "1\n2\n3\n4\n9\n");
}

static void test_shadowing_and_slot_reuse(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: integer = 1\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE SHADOW VARIABLE x: string = \"inner\"\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "\tIF TRUE:\n"
        "\t\tIMMUTABLE VALUE VARIABLE y: ARRAY OF string = ARRAY \"a\", \"b\" END\n"
        "\t\tprint(y AT 1)\n"
        "\tEND\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        "inner\nb\n1\n");
}

static void test_error_location_from_line_table(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN xs AT 10\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(ARRAY 1, 2 END))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "TEST.frey:2:"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "out of bounds"));
}

static void test_disasm_golden(void) {
    const char *source =
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1 + 2)\n"
        "END FUNCTION main\n";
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
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION total(IMMUTABLE VALUE nodes: SHARED ARRAY OF Node) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN nodes AT 0.value + nodes AT 0.items AT 0.value\n"
        "END FUNCTION total\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE keep: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 5) END AS SHARED ARRAY OF Node\n"
        "\tBIND keep TO keep AT 0.items\n"
        "\tprint(total(keep) + total(ARRAY keep END AT 0))\n"
        "END FUNCTION main\n");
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
