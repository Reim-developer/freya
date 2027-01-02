#include "freya/jit.h"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include "freya/gc.h"
#include "freya/value.h"
#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

/* Differential check: forced JIT (threshold 1) and no-JIT must agree
   on status, stdout, and diagnostics. */
static void expect_differential(const char *source) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

static const char *FIB =
    "PRIVATE FUNCTION fib(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tIF n LESS THAN 2:\n"
    "\t\tRETURN n\n"
    "\tEND\n"
    "\tRETURN fib(n - 1) + fib(n - 2)\n"
    "END FUNCTION fib\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(fib(20))\n"
    "END FUNCTION main\n";

static void test_fib_differential_and_compiled(void) {
    RunResult jit = run_source_options(FIB, 1, 1);
    TEST_ASSERT_EQUAL_INT(0, jit.status);
    TEST_ASSERT_EQUAL_STRING("6765\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
    TEST_ASSERT_TRUE(jit.stats.jit_calls > 100);
#endif
    expect_differential(FIB);
}

static void test_threshold_and_no_jit(void) {
    const char *source =
        "PRIVATE FUNCTION inc(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n + 1\n"
        "END FUNCTION inc\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..50:\n"
        "\t\tBIND total + inc(i) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    RunResult cold = run_source_options(source, 1, 100);
    RunResult off = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_STRING("1275\n", cold.output);
#if FREYA_JIT_SUPPORTED
    /* The threshold still gates inc (50 calls at a threshold of
       100), so the only compiled function is main itself, which
       compiles eagerly because it contains the loop. */
    TEST_ASSERT_EQUAL_UINT(1, cold.stats.jit_compiled);
#else
    TEST_ASSERT_EQUAL_UINT(0, cold.stats.jit_compiled);
#endif
    TEST_ASSERT_EQUAL_UINT(0, off.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT(0, off.stats.jit_calls);
    expect_differential(source);
}

static void test_loops_float_boolean_differential(void) {
    expect_differential(
        "PRIVATE FUNCTION score(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE float:\n"
        "\tMUTABLE VALUE VARIABLE total: float = 0.0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tIF i % 3 EQUAL 0 AND NOT FALSE:\n"
        "\t\t\tBIND total + 1.5 TO total\n"
        "\t\tELSE IF i % 3 EQUAL 1 OR FALSE:\n"
        "\t\t\tBIND total - 0.25 TO total\n"
        "\t\tELSE:\n"
        "\t\t\tBIND total * 1.0 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION score\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(score(30))\n"
        "\tprint(score(30) GREATER THAN 1.0)\n"
        "END FUNCTION main\n");
}

static void test_integer_div_mod_neg_differential(void) {
    expect_differential(
        "PRIVATE FUNCTION calc(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a / b * 10 + a % b - -b\n"
        "END FUNCTION calc\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(calc(7, 2))\n"
        "\tprint(calc(-7, 2))\n"
        "\tprint((-9223372036854775807 - 1) % -1)\n"
        "END FUNCTION main\n");
}

static void test_overflow_error_differential(void) {
    const char *source =
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n + 1\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(9223372036854775807))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "integer overflow"));
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "TEST.frey:2:"));
    expect_differential(source);
}

static void test_div_zero_error_differential(void) {
    expect_differential(
        "PRIVATE FUNCTION DIV(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a / b\n"
        "END FUNCTION DIV\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(DIV(1, 0))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION DIV(IMMUTABLE VALUE a: float, IMMUTABLE VALUE b: float) RETURNS IMMUTABLE VALUE float:\n"
        "\tRETURN a / b\n"
        "END FUNCTION DIV\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(DIV(1.0, 0.0))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION mod(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN a % b\n"
        "END FUNCTION mod\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(mod(1, 0))\n"
        "END FUNCTION main\n");
}

static void test_recursion_limit_differential(void) {
    const char *source =
        "PRIVATE FUNCTION f(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN f(n + 1)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(0))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "recursion limit"));
    expect_differential(source);
}

static void test_direct_scalar_calls(void) {
    /* Compiled scalar callees are called directly from scalar
       native code; depth accounting, error propagation, and the
       entry statistics must match the helper path exactly. */
    const char *source =
        "PRIVATE FUNCTION down(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN 0\n"
        "\tEND\n"
        "\tRETURN down(n - 1) + 1\n"
        "END FUNCTION down\n"
        "PRIVATE FUNCTION even(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE boolean:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN TRUE\n"
        "\tEND\n"
        "\tRETURN odd(n - 1)\n"
        "END FUNCTION even\n"
        "PRIVATE FUNCTION odd(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE boolean:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN FALSE\n"
        "\tEND\n"
        "\tRETURN even(n - 1)\n"
        "END FUNCTION odd\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(down(200))\n"
        "\tprint(even(200))\n"
        "\tprint(odd(201))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(0, jit.status);
    TEST_ASSERT_EQUAL_STRING("200\ntrue\ntrue\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_calls > 500);
#endif
    expect_differential(source);
    /* Exact depth boundary and overflow inside a direct chain. */
    expect_differential(
        "PRIVATE FUNCTION down(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN 0\n"
        "\tEND\n"
        "\tRETURN down(n - 1) + 1\n"
        "END FUNCTION down\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(down(253))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION down(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN 0\n"
        "\tEND\n"
        "\tRETURN down(n - 1) + 1\n"
        "END FUNCTION down\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(down(254))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN 9223372036854775807 + 1\n"
        "\tEND\n"
        "\tRETURN boom(n - 1)\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(50))\n"
        "END FUNCTION main\n");
}

static void test_scalar_peephole_differential(void) {
    /* Constant-operand, compare-jump, result-store, and hot-local
       update fusions must keep values and diagnostics identical. */
    expect_differential(
        "PRIVATE FUNCTION calc(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN n:\n"
        "\t\tBIND total + i * 3 - i % 7 + i / 2 TO total\n"
        "\t\tBIND total & 4095 | 16 ^ 5 TO total\n"
        "\t\tBIND total << 2 >> 1 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION calc\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(calc(100))\n"
        "\tprint(calc(0))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION check(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n EQUAL 3:\n"
        "\t\tRETURN 1\n"
        "\tEND\n"
        "\tIF n NOT EQUAL 3 AND n LESS THAN OR EQUAL 10 AND n GREATER THAN OR EQUAL 0:\n"
        "\t\tRETURN 2\n"
        "\tEND\n"
        "\tIF n GREATER THAN 10 OR n LESS THAN 0:\n"
        "\t\tRETURN 3\n"
        "\tEND\n"
        "\tRETURN 4\n"
        "END FUNCTION check\n"
        "PRIVATE FUNCTION fcheck(IMMUTABLE VALUE x: float) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF x EQUAL 1.5:\n"
        "\t\tRETURN 1\n"
        "\tEND\n"
        "\tIF x NOT EQUAL 1.5 AND x LESS THAN 2.0 AND x LESS THAN OR EQUAL 2.0:\n"
        "\t\tRETURN 2\n"
        "\tEND\n"
        "\tIF x GREATER THAN 2.0 OR x GREATER THAN OR EQUAL 2.0:\n"
        "\t\tRETURN 3\n"
        "\tEND\n"
        "\tRETURN 4\n"
        "END FUNCTION fcheck\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(check(3))\n"
        "\tprint(check(5))\n"
        "\tprint(check(50))\n"
        "\tprint(fcheck(1.5))\n"
        "\tprint(fcheck(1.0))\n"
        "\tprint(fcheck(3.0))\n"
        "\tMUTABLE VALUE VARIABLE big: float = 1e308\n"
        "\tMUTABLE VALUE VARIABLE inf: float = big * 10.0\n"
        "\tprint(fcheck(inf - inf))\n"
        "END FUNCTION main\n");
    /* Fused overflow, shift, and hot-update diagnostics. */
    expect_differential(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n * 9223372036854775807\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(2))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = n\n"
        "\tBIND total + 9223372036854775807 TO total\n"
        "\tRETURN total\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(1))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n << 64\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(1))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n % 0\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(1))\n"
        "END FUNCTION main\n");
}

static void test_index_load_fast_path_differential(void) {
    expect_differential(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 10, 20, 30, 40 END\n"
        "\tIMMUTABLE VALUE VARIABLE words: ARRAY OF string = ARRAY \"a\", \"bb\", \"ccc\" END\n"
        "\tIMMUTABLE VALUE VARIABLE points: ARRAY OF Point = ARRAY NEW Point(x: 1, y: 2) END\n"
        "\tIMMUTABLE VALUE VARIABLE nested: ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1, 2 END, ARRAY 3 END END\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN n:\n"
        "\t\tBIND total + values AT (i % 4) + len(words AT (i % 3)) TO total\n"
        "\t\tBIND total + points AT 0.x + nested AT 0 AT 1 TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(\"hello\" AT 1)\n"
        "\tRETURN total\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(work(50))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tprint(values AT 5)\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE values: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
        "\tprint(values AT (-1))\n"
        "END FUNCTION main\n");
}

static void test_general_peephole_differential(void) {
    /* Constant-operand, compare-jump, and local-update fusions in
       general code, including sized-numeric and string fallbacks
       through the kind check. */
    expect_differential(
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE small: i32 = 1\n"
        "\tMUTABLE VALUE VARIABLE text: string = \"x\"\n"
        "\tWHILE i LESS THAN n:\n"
        "\t\tBIND total + i * 3 - i % 7 TO total\n"
        "\t\tIF total GREATER THAN 1000:\n"
        "\t\t\tBIND total - 500 TO total\n"
        "\t\tEND\n"
        "\t\tBIND small + 1 TO small\n"
        "\t\tBIND text + \"y\" TO text\n"
        "\t\tIF len(text) GREATER THAN 10:\n"
        "\t\t\tBIND \"x\" TO text\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(text)\n"
        "\tRETURN total + (small AS integer)\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(work(100))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION work(IMMUTABLE VALUE x: float) RETURNS IMMUTABLE VALUE string:\n"
        "\tIF x LESS THAN 1.5:\n"
        "\t\tRETURN \"low\"\n"
        "\tEND\n"
        "\tIF x GREATER THAN OR EQUAL 1.5:\n"
        "\t\tRETURN \"high\"\n"
        "\tEND\n"
        "\tRETURN \"nan\"\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE big: float = 1e308\n"
        "\tMUTABLE VALUE VARIABLE inf: float = big * 10.0\n"
        "\tprint(work(1.0))\n"
        "\tprint(work(2.0))\n"
        "\tprint(work(inf - inf))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = n\n"
        "\tBIND total + 9223372036854775807 TO total\n"
        "\tRETURN total\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(work(1))\n"
        "END FUNCTION main\n");
}

static void test_mixed_jit_vm_calls(void) {
    /* hot() compiles on the scalar path; label() uses strings and
       compiles on the general path; each calls across the boundary. */
    const char *source =
        "PRIVATE FUNCTION label(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tIF n GREATER THAN 10:\n"
        "\t\tRETURN \"big\"\n"
        "\tEND\n"
        "\tRETURN \"small\"\n"
        "END FUNCTION label\n"
        "PRIVATE FUNCTION hot(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION hot\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(label(hot(5)))\n"
        "\tprint(hot(100))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_STRING("small\n4950\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
}

static void test_jit_calls_vm_callee(void) {
    /* A scalar-signature function whose body contains a builtin
       compiles on the general path and is called from a caller that
       also compiles; the builtin runs through the shared handler. */
    const char *source =
        "PRIVATE FUNCTION traced(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tprint(n)\n"
        "\tRETURN n * 2\n"
        "END FUNCTION traced\n"
        "PRIVATE FUNCTION caller(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN traced(n) + 1\n"
        "END FUNCTION caller\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(caller(21))\n"
        "END FUNCTION main\n";
    expect_differential(source);
}

static void test_generic_instantiation_jit(void) {
    const char *source =
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200:\n"
        "\t\tBIND total + identity OF integer(i) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 100);
    TEST_ASSERT_EQUAL_STRING("19900\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
}

static void test_eligibility_boundaries(void) {
    const char *source =
        "PRIVATE FUNCTION scalar(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n * 2\n"
        "END FUNCTION scalar\n"
        "PRIVATE FUNCTION heap(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY n END\n"
        "\tRETURN xs AT 0\n"
        "END FUNCTION heap\n"
        "PRIVATE FUNCTION text() RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"x\"\n"
        "END FUNCTION text\n"
        "PRIVATE GENERATOR FUNCTION gen(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tYIELD n\n"
        "END FUNCTION gen\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(scalar(1) + heap(2))\n"
        "\tprint(text())\n"
        "\tprint(gen(3).sum())\n"
        "END FUNCTION main\n";
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    size_t i;
    FreyaJitKind scalar_kind = FREYA_JIT_NONE;
    FreyaJitKind heap_kind = FREYA_JIT_NONE;
    FreyaJitKind text_kind = FREYA_JIT_NONE;
    FreyaJitKind gen_kind = FREYA_JIT_GENERAL;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    for (i = 0; i < compiled->function_count; i++) {
        const char *name = compiled->functions[i].name;
        FreyaJitKind kind = FREYA_JIT_NONE;
        int ok = freya_jit_analyze(compiled, i, &kind, NULL, NULL);
        if (strcmp(name, "scalar") == 0) scalar_kind = ok ? kind : FREYA_JIT_NONE;
        if (strcmp(name, "heap") == 0) heap_kind = ok ? kind : FREYA_JIT_NONE;
        if (strcmp(name, "text") == 0) text_kind = ok ? kind : FREYA_JIT_NONE;
        if (strcmp(name, "gen") == 0) gen_kind = ok ? kind : FREYA_JIT_NONE;
    }
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_SCALAR, scalar_kind);
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_GENERAL, heap_kind);
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_GENERAL, text_kind);
    /* Generator bodies compile on the general path as native
       state machines; YIELD is never scalar. */
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_GENERAL, gen_kind);
#else
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_NONE, scalar_kind);
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_NONE, heap_kind);
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_NONE, text_kind);
    TEST_ASSERT_EQUAL_INT(FREYA_JIT_NONE, gen_kind);
#endif
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
}

static void test_windows_unwind_registered(void) {
    /* On Windows every compiled function (scalar, general, and
       generator) registers unwind information the OS can find
       with RtlLookupFunctionEntry, and freeing the code
       deregisters it. Elsewhere there is no registration. */
    const char *source =
        "PRIVATE FUNCTION scalar(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n + 1\n"
        "END FUNCTION scalar\n"
        "PRIVATE FUNCTION heap(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"v{n}\"\n"
        "END FUNCTION heap\n"
        "PRIVATE GENERATOR FUNCTION gen(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tYIELD n\n"
        "END FUNCTION gen\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(scalar(1))\n"
        "\tprint(heap(2))\n"
        "\tprint(gen(3).sum())\n"
        "END FUNCTION main\n";
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    size_t i;
    size_t checked = 0;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    for (i = 0; i < compiled->function_count; i++) {
        FreyaJitCode *code = freya_jit_compile(compiled, i);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_NOT_NULL(code);
#else
        TEST_ASSERT_NULL(code);
        continue;
#endif
#if defined(_WIN32)
        {
            void *entry = NULL;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION found;
            TEST_ASSERT_TRUE(freya_jit_code_has_unwind(code));
            if (freya_jit_code_kind(code) == FREYA_JIT_SCALAR) {
                FreyaJitEntry fn = freya_jit_code_entry(code);
                memcpy(&entry, &fn, sizeof entry);
            } else {
                FreyaJitGeneralEntry fn =
                    freya_jit_code_general_entry(code);
                memcpy(&entry, &fn, sizeof entry);
            }
            found = RtlLookupFunctionEntry((DWORD64)(uintptr_t)entry,
                                           &base, NULL);
            TEST_ASSERT_NOT_NULL(found);
            TEST_ASSERT_EQUAL_UINT64((DWORD64)(uintptr_t)entry, base);
            TEST_ASSERT_EQUAL_UINT(0, found->BeginAddress);
#if defined(_M_X64)
            TEST_ASSERT_TRUE(found->EndAddress > 0);
            TEST_ASSERT_TRUE(found->UnwindInfoAddress >
                             found->EndAddress);
#endif
            checked++;
            freya_jit_code_free(code);
            /* Deregistered: the address no longer resolves. */
            TEST_ASSERT_NULL(RtlLookupFunctionEntry(
                (DWORD64)(uintptr_t)entry, &base, NULL));
        }
#else
        TEST_ASSERT_FALSE(freya_jit_code_has_unwind(code));
        checked++;
        freya_jit_code_free(code);
#endif
    }
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(checked >= 3);
#endif
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
}

static void test_bitwise_shift_differential(void) {
    const char *source =
        "PRIVATE FUNCTION mix(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tBIND total + ((i << 2) & 60) + (i >> 1) + (~i & 3) TO total\n"
        "\t\tBIND total | (i ^ 5) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION mix\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(mix(50))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
    expect_differential(
        "PRIVATE FUNCTION bad(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1 << n\n"
        "END FUNCTION bad\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(bad(64))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION power(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n ** 3 DIV 2\n"
        "END FUNCTION power\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(power(10))\n"
        "END FUNCTION main\n");
}

/* Heap differential: forced JIT must agree with the VM and the heap
   functions must actually compile (main plus at least one more
   function), never silently fall back. A program whose callees all
   splice into main, map callback included, compiles and enters
   main alone; that program states its own minimum. */
static void expect_heap_differential_min(const char *source,
                                         size_t minimum) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= minimum,
                             "heap functions did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= minimum);
#else
    (void)minimum;
#endif
    expect_differential(source);
}

static void expect_heap_differential(const char *source) {
    expect_heap_differential_min(source, 2);
}

static void test_heap_strings_arrays_structs_tuples(void) {
    expect_heap_differential(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD label: string\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION describe(IMMUTABLE VALUE p: Point, IMMUTABLE VALUE scale: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tMUTABLE VALUE VARIABLE points: ARRAY OF Point = ARRAY p, NEW Point( x: p.x * scale, label: p.label + \"!\" ) END\n"
        "\tIMMUTABLE VALUE VARIABLE pair: (integer, string) = (points AT 1.x, points AT 1.label)\n"
        "\tBIND pair.0 + 1 TO points AT 0.x\n"
        "\tRETURN \"{pair.1}:{points AT 0.x}:{len(points)}\"\n"
        "END FUNCTION describe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(describe(NEW Point(x: 3, label: \"p\"), 4))\n"
        "\tprint(\"ab\" * 3 + \"c\" AT 0..1)\n"
        "END FUNCTION main\n");
}

static void test_heap_enums_option_result_propagation(void) {
    /* Every callee splices into main, the map callback
       included, so main alone compiles and enters. */
    expect_heap_differential_min(
        "PRIVATE ENUMERATION Shape:\n"
        "\tCircle(float)\n"
        "\tRect((float, float))\n"
        "\tUnit\n"
        "END ENUMERATION Shape\n"
        "PRIVATE FUNCTION area(IMMUTABLE VALUE shape: Shape) RETURNS IMMUTABLE VALUE float:\n"
        "\tMATCH shape:\n"
        "\t\tCASE Shape::Circle(IMMUTABLE VALUE r):\n"
        "\t\t\tRETURN 3.0 * r * r\n"
        "\t\tEND\n"
        "\t\tCASE Shape::Rect(IMMUTABLE VALUE pair):\n"
        "\t\t\tRETURN pair.0 * pair.1\n"
        "\t\tEND\n"
        "\t\tCASE Shape::Unit:\n"
        "\t\t\tRETURN 1.0\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION area\n"
        "PRIVATE FUNCTION half(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Result OF integer AND string:\n"
        "\tIF n % 2 EQUAL 1:\n"
        "\t\tRETURN Failure(\"odd\")\n"
        "\tEND\n"
        "\tRETURN Success(n / 2)\n"
        "END FUNCTION half\n"
        "PRIVATE FUNCTION quarter(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE Result OF integer AND string:\n"
        "\tIMMUTABLE VALUE VARIABLE h: integer = half(n) OTHERWISE ERROR\n"
        "\tRETURN half(h)\n"
        "END FUNCTION quarter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(area(Shape::Circle(2.0)))\n"
        "\tprint(area(Shape::Rect((2.0, 5.0))))\n"
        "\tprint(area(Shape::Unit))\n"
        "\tprint(quarter(20).value_or(-1))\n"
        "\tprint(quarter(6).value_or(-1))\n"
        "\tIMMUTABLE VALUE VARIABLE maybe: Maybe OF string = Some(\"x\")\n"
        "\tprint(maybe.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE s: string) RETURNS IMMUTABLE VALUE string THEN s + s).value_or(\"?\"))\n"
        "END FUNCTION main\n",
        1);
}

static void test_heap_maps_sets(void) {
    expect_heap_differential(
        "PRIVATE FUNCTION tally(IMMUTABLE VALUE words: ARRAY OF string) RETURNS IMMUTABLE VALUE Map OF string TO integer:\n"
        "\tMUTABLE VALUE VARIABLE counts: Map OF string TO integer = Map OF string TO integer { }\n"
        "\tFOR IMMUTABLE VALUE word: string IN words:\n"
        "\t\tcounts.insert(word, counts.get(word).value_or(0) + 1)\n"
        "\tEND\n"
        "\tRETURN counts\n"
        "END FUNCTION tally\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE counts: Map OF string TO integer = tally(ARRAY \"a\", \"b\", \"a\", \"c\", \"b\", \"a\" END)\n"
        "\tprint(counts AT \"a\")\n"
        "\tprint(counts AT \"b\")\n"
        "\tprint(len(counts))\n"
        "\tMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer { 1, 2, 3 }\n"
        "\tprint(seen.add(2))\n"
        "\tprint(seen.add(4))\n"
        "\tprint(4 IN seen)\n"
        "\tprint(\"a\" IN counts)\n"
        "END FUNCTION main\n");
}

static void test_heap_closures_cells(void) {
    /* The factory and apply splice into main and both
       closures splice at their call sites, so main alone
       compiles and enters. */
    expect_heap_differential_min(
        "PRIVATE FUNCTION make_counter(IMMUTABLE VALUE start: integer) RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE count: integer = start\n"
        "\tRETURN ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE count () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tBIND count + 1 TO count\n"
        "\t\tRETURN count\n"
        "\tEND\n"
        "END FUNCTION make_counter\n"
        "PRIVATE FUNCTION apply(IMMUTABLE VALUE f: Function(IMMUTABLE VALUE string) RETURNS IMMUTABLE VALUE string, IMMUTABLE VALUE value: string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN f(value)\n"
        "END FUNCTION apply\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE counter: Function() RETURNS IMMUTABLE VALUE integer = make_counter(40)\n"
        "\tprint(counter())\n"
        "\tprint(counter())\n"
        "\tMUTABLE VALUE VARIABLE suffix: string = \"!\"\n"
        "\tprint(apply(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE suffix (IMMUTABLE VALUE s: string) RETURNS IMMUTABLE VALUE string THEN s + suffix, \"hi\"))\n"
        "\tBIND \"?\" TO suffix\n"
        "\tprint(apply(ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE suffix (IMMUTABLE VALUE s: string) RETURNS IMMUTABLE VALUE string THEN s + suffix, \"hi\"))\n"
        "END FUNCTION main\n", 1);
}

static void test_heap_methods_writeback(void) {
    /* bump calls step, so it is not a leaf; it splices into
       main as a nested transform with step spliced inside
       it, so only main compiles and the writeback runs in
       the spliced body. */
    {
        const char *source =
            "PRIVATE FUNCTION step(IMMUTABLE VALUE by: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\tRETURN by\n"
            "END FUNCTION step\n"
            "PRIVATE STRUCTURE Counter:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Counter\n"
            "IMPLEMENT Counter:\n"
            "\tPUBLIC FUNCTION bump(MUTABLE VALUE SELF: Counter, IMMUTABLE VALUE by: integer) RETURNS IMMUTABLE VALUE integer:\n"
            "\t\tBIND SELF.value + step(by) TO SELF.value\n"
            "\t\tRETURN SELF.value\n"
            "\tEND FUNCTION bump\n"
            "END IMPLEMENT Counter\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(value: 10)\n"
            "\tprint(counter.bump(5))\n"
            "\tprint(counter.value)\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 3, 1, 2 END\n"
            "\txs.push(4)\n"
            "\txs.sort()\n"
            "\tprint(xs AT 0 + xs AT 3)\n"
            "\tprint(xs.pop().value_or(-1))\n"
            "\tprint(len(xs))\n"
            "END FUNCTION main\n";
        RunResult jit = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_EQUAL_INT(1, jit.stats.jit_compiled);
#endif
        expect_differential(source);
    }
}

static void test_heap_adapters_core_methods(void) {
    expect_heap_differential(
        "PRIVATE FUNCTION pipeline(IMMUTABLE VALUE values: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN values.map(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN x * x)\n"
        "\t\t.filter(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE boolean THEN x % 2 EQUAL 0)\n"
        "\t\t.fold(0, ANONYMOUS FUNCTION (IMMUTABLE VALUE acc: integer, IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer THEN acc + x)\n"
        "END FUNCTION pipeline\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(pipeline(ARRAY 1, 2, 3, 4, 5, 6 END))\n"
        "\tprint((0..100).take(4).sum())\n"
        "\tprint(ARRAY \"a\", \"b\" END.enumerate().collect() AT 1.second)\n"
        "\tprint(ARRAY \"x\", \"y\" END.zip(ARRAY 10, 20 END).collect() AT 1.second)\n"
        "\tprint(\"  Freya  \".trim().upper())\n"
        "\tprint(\"a,b,c\".split(\",\") AT 1)\n"
        "\tprint(ARRAY \"1\", \"2\", \"3\" END.join(\"-\"))\n"
        "END FUNCTION main\n");
}

static void test_heap_builtins_std_json(void) {
    expect_heap_differential(
        "FROM std IMPORT json\n"
        "FROM std IMPORT random\n"
        "PRIVATE FUNCTION render(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tIMMUTABLE VALUE VARIABLE text: string = \"{n}\"\n"
        "\tMATCH json::parse(\"[1, 2]\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tRETURN text + json::stringify(value)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tRETURN message\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION render\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(render(7))\n"
        "\tprint(len(\"freya\") + (2.9 AS integer))\n"
        "\tprint(abs(-3) + max(1, 9))\n"
        "\trandom::seed(42)\n"
        "\tprint(random::integer(1, 100))\n"
        "END FUNCTION main\n");
}

static void test_heap_sized_character_range_slice(void) {
    expect_heap_differential(
        "PRIVATE FUNCTION mix(IMMUTABLE VALUE a: i32, IMMUTABLE VALUE b: u64) RETURNS IMMUTABLE VALUE string:\n"
        "\tIMMUTABLE VALUE VARIABLE c: character = \"x\" AT 0\n"
        "\tIMMUTABLE VALUE VARIABLE r: range = 2..5\n"
        "\tMUTABLE VALUE VARIABLE total: u64 = b + 1u64\n"
        "\tFOR IMMUTABLE VALUE i: integer IN r:\n"
        "\t\tBIND total + (i AS u64) TO total\n"
        "\tEND\n"
        "\tRETURN \"{a + 1i32}:{total}:{c}:{3 IN r}\"\n"
        "END FUNCTION mix\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(mix(41i32, 10u64))\n"
        "\tprint(2 ** 10)\n"
        "\tprint(-7 DIV 2)\n"
        "\tprint(2.0 ** 0.5 GREATER THAN 1.4)\n"
        "\tprint(\"hello\" AT 1..4)\n"
        "\tprint(ARRAY 1, 2, 3, 4 END AT 1..3 AT 1)\n"
        "\tprint(\"ell\" IN \"hello\")\n"
        "\tprint(0.1f32 + 0.2f32)\n"
        "END FUNCTION main\n");
}

static void test_heap_generator_callee(void) {
    /* The generator body and the heap function it calls both
       compile; pulling through adapters from native code keeps
       one depth limit and ownership discipline. */
    expect_heap_differential(
        "PRIVATE FUNCTION label(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"v{n}\"\n"
        "END FUNCTION label\n"
        "PRIVATE GENERATOR FUNCTION labels(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE Iterator OF string:\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..limit:\n"
        "\t\tYIELD label(i)\n"
        "\tEND\n"
        "END FUNCTION labels\n"
        "PRIVATE FUNCTION collect_labels(IMMUTABLE VALUE limit: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN labels(limit).collect().join(\",\")\n"
        "END FUNCTION collect_labels\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(collect_labels(4))\n"
        "END FUNCTION main\n");
}

static void test_heap_error_differential(void) {
    expect_differential(
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE kept: string = \"kept\" + \"!\"\n"
        "\tRETURN xs AT 9 + len(kept)\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(ARRAY 1 END))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION deep(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF string = ARRAY \"x{n}\" END\n"
        "\tRETURN deep(n + 1) + xs AT 0\n"
        "END FUNCTION deep\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(deep(0))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION check(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tassert(n GREATER THAN 0, \"must be positive\")\n"
        "\tRETURN n\n"
        "END FUNCTION check\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(check(-1))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tBIND 2 TO xs AT 9\n"
        "END FUNCTION main\n");
}

/* Aggressive collection (threshold 1) through JIT-compiled heap
   functions: reachable cycles in native frames survive, dropped
   cycles are reclaimed, and the live-object count returns to
   baseline on success and error paths. */
static void expect_jit_gc_no_leak(const char *source,
                                  const char *output) {
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult jit = run_source_options(source, 1, 1);
    freya_gc_set_root_threshold(previous);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 2);
#endif
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "heap objects leaked under JIT GC");
    expect_differential(source);
}

static void test_jit_gc_cycle_churn(void) {
    expect_jit_gc_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION churn(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND nodes TO nodes AT 0.items\n"
        "\t\tBIND total + nodes AT 0.items AT 0.value TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION churn\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(churn(2000))\n"
        "END FUNCTION main\n",
        "1999000\n");
}

static void test_jit_gc_reachable_cycle_in_native_frame(void) {
    /* probe calls identity and the len builtin, so it is
       not a leaf and compiles as its own function instead
       of splicing into main under the raised inline
       budget; the share conversions in its body splice
       with a callee now and no longer bar it alone. */
    expect_jit_gc_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION identity(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION probe(IMMUTABLE VALUE keep: SHARED ARRAY OF Node, IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tMUTABLE VALUE VARIABLE drop: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: i) END AS SHARED ARRAY OF Node\n"
        "\t\tBIND drop TO drop AT 0.items\n"
        "\t\tBIND total + identity(keep AT 0.items AT 0.value + len(keep) - 1) TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE keep: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: 3) END AS SHARED ARRAY OF Node\n"
        "\tBIND keep TO keep AT 0.items\n"
        "\tprint(probe(keep, 500))\n"
        "\tprint(keep AT 0.items AT 0.items AT 0.value)\n"
        "END FUNCTION main\n",
        "1500\n3\n");
}

static void test_jit_gc_closure_array_cycle(void) {
    /* A closure capturing an array that contains the closure. */
    expect_jit_gc_no_leak(
        "PRIVATE FUNCTION make() RETURNS IMMUTABLE VALUE Function() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE holder: ARRAY OF (Function() RETURNS IMMUTABLE VALUE integer) = ARRAY END\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE holder () RETURNS IMMUTABLE VALUE integer THEN len(holder)\n"
        "\tholder.push(f)\n"
        "\tRETURN f\n"
        "END FUNCTION make\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200:\n"
        "\t\tIMMUTABLE VALUE VARIABLE f: Function() RETURNS IMMUTABLE VALUE integer = make()\n"
        "\t\tBIND total + f() TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "200\n");
}

static void test_jit_gc_map_value_cycle(void) {
    expect_jit_gc_no_leak(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION build(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE table: Map OF string TO (SHARED ARRAY OF Node) = Map OF string TO (SHARED ARRAY OF Node) { }\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: n) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\ttable.insert(\"self\", nodes)\n"
        "\tRETURN table AT \"self\" AT 0.items AT 0.value\n"
        "END FUNCTION build\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..500:\n"
        "\t\tBIND total + build(i) TO total\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "124750\n");
}

static void test_jit_gc_error_with_live_cycle(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult jit = run_source_options(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC MUTABLE VALUE FIELD items: SHARED ARRAY OF Node\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Node\n"
        "PRIVATE FUNCTION boom(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE nodes: SHARED ARRAY OF Node = ARRAY NEW Node(items: ARRAY END AS SHARED ARRAY OF Node, value: n) END AS SHARED ARRAY OF Node\n"
        "\tBIND nodes TO nodes AT 0.items\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY nodes AT 0.value END\n"
        "\tRETURN xs AT 9\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom(1))\n"
        "END FUNCTION main\n",
        1, 1);
    freya_gc_set_root_threshold(previous);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline,
                                   freya_runtime_live_objects(),
                                   "cycle leaked on JIT error path");
}

/* Hostile bytecode cannot crash the JIT compiler: mutated chunks
   are rejected by eligibility and stay on the VM. */
static FreyaCompiledProgram *compile_for_mutation(const char *source,
                                                  FreyaArena **arena_out) {
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    if (!freya_check(arena, &parsed.program, &diags)) {
        freya_arena_free(arena);
        return NULL;
    }
    compiled = freya_compile(arena, &parsed.program, &diags);
    *arena_out = arena;
    return compiled;
}

static void test_hostile_bytecode_rejected(void) {
    static const char *source =
        "PRIVATE FUNCTION heap(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..n:\n"
        "\t\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY i END\n"
        "\t\tBIND total + xs AT 0 TO total\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION heap\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(heap(3))\n"
        "END FUNCTION main\n";
    int mutation;
    for (mutation = 0; mutation < 6; mutation++) {
        FreyaArena *arena = NULL;
        FreyaCompiledProgram *compiled =
            compile_for_mutation(source, &arena);
        size_t i;
        size_t heap_index = 0;
        TEST_ASSERT_NOT_NULL(compiled);
        for (i = 0; i < compiled->function_count; i++) {
            if (strcmp(compiled->functions[i].name, "heap") == 0) {
                heap_index = i;
            }
        }
        {
            FreyaChunk *chunk =
                &compiled->functions[heap_index].chunk;
            size_t at;
            if (mutation == 0) {
                /* Baseline: unmutated chunk is eligible. */
            } else if (mutation == 1) {
                chunk->code[0] = FREYA_OPCODE_YIELD;
            } else if (mutation == 2) {
                for (at = 0; at < chunk->count; at++) {
                    if (chunk->code[at] == FREYA_OPCODE_LOAD_LOCAL) {
                        chunk->code[at + 1] = 0xFF;
                        chunk->code[at + 2] = 0x03;
                        break;
                    }
                }
            } else if (mutation == 3) {
                for (at = 0; at < chunk->count; at++) {
                    if (chunk->code[at] ==
                        FREYA_OPCODE_JUMP_IF_FALSE) {
                        chunk->code[at + 1] += 1;
                        break;
                    }
                }
            } else if (mutation == 4) {
                for (at = 0; at < chunk->count; at++) {
                    if (chunk->code[at] == FREYA_OPCODE_BUILD_ARRAY) {
                        chunk->code[at + 1] = 9;
                        break;
                    }
                }
            } else {
                chunk->count -= 10;
            }
        }
#if FREYA_JIT_SUPPORTED
        if (mutation == 0) {
            TEST_ASSERT_TRUE(freya_jit_eligible(compiled, heap_index,
                                                NULL));
        } else {
            FreyaJitCode *code;
            TEST_ASSERT_FALSE(freya_jit_eligible(compiled, heap_index,
                                                 NULL));
            code = freya_jit_compile(compiled, heap_index);
            TEST_ASSERT_NULL(code);
        }
#endif
        freya_compiled_program_free(compiled);
        freya_arena_free(arena);
    }
}


/* Small scalar leaf callees are inlined into a scalar caller at
   compile time. The differential covers branchy bodies with early
   returns and extra locals, an overflow reported inside the
   inlined callee at its own span, and the recursion depth limit
   still firing at an inlined call site. */
static void test_small_callee_inlining_differential(void) {
    expect_differential(
        "PRIVATE FUNCTION clamp_step(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE adjusted: integer = n\n"
        "\tIF adjusted GREATER THAN 10:\n"
        "\t\tRETURN 10\n"
        "\tELSE IF adjusted LESS THAN 0:\n"
        "\t\tRETURN 0\n"
        "\tEND\n"
        "\tBIND adjusted + 1 TO adjusted\n"
        "\tRETURN adjusted\n"
        "END FUNCTION clamp_step\n"
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN n:\n"
        "\t\tBIND total + (clamp_step(i - 5)) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(work(100))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION bump(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n + 1\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION work(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = n\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 3:\n"
        "\t\tBIND bump(total) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION work\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(work(9223372036854775806))\n"
        "END FUNCTION main\n");
    expect_differential(
        "PRIVATE FUNCTION leaf(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN n + 1\n"
        "END FUNCTION leaf\n"
        "PRIVATE FUNCTION dive(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n EQUAL 0:\n"
        "\t\tRETURN leaf(n)\n"
        "\tEND\n"
        "\tRETURN dive(n - 1) + leaf(n)\n"
        "END FUNCTION dive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(dive(300))\n"
        "END FUNCTION main\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fib_differential_and_compiled);
    RUN_TEST(test_threshold_and_no_jit);
    RUN_TEST(test_loops_float_boolean_differential);
    RUN_TEST(test_integer_div_mod_neg_differential);
    RUN_TEST(test_overflow_error_differential);
    RUN_TEST(test_div_zero_error_differential);
    RUN_TEST(test_recursion_limit_differential);
    RUN_TEST(test_direct_scalar_calls);
    RUN_TEST(test_scalar_peephole_differential);
    RUN_TEST(test_index_load_fast_path_differential);
    RUN_TEST(test_general_peephole_differential);
    RUN_TEST(test_mixed_jit_vm_calls);
    RUN_TEST(test_jit_calls_vm_callee);
    RUN_TEST(test_generic_instantiation_jit);
    RUN_TEST(test_eligibility_boundaries);
    RUN_TEST(test_bitwise_shift_differential);
    RUN_TEST(test_heap_strings_arrays_structs_tuples);
    RUN_TEST(test_heap_enums_option_result_propagation);
    RUN_TEST(test_heap_maps_sets);
    RUN_TEST(test_heap_closures_cells);
    RUN_TEST(test_heap_methods_writeback);
    RUN_TEST(test_heap_adapters_core_methods);
    RUN_TEST(test_heap_builtins_std_json);
    RUN_TEST(test_heap_sized_character_range_slice);
    RUN_TEST(test_heap_generator_callee);
    RUN_TEST(test_heap_error_differential);
    RUN_TEST(test_jit_gc_cycle_churn);
    RUN_TEST(test_jit_gc_reachable_cycle_in_native_frame);
    RUN_TEST(test_jit_gc_closure_array_cycle);
    RUN_TEST(test_jit_gc_map_value_cycle);
    RUN_TEST(test_jit_gc_error_with_live_cycle);
    RUN_TEST(test_windows_unwind_registered);
    RUN_TEST(test_small_callee_inlining_differential);
    RUN_TEST(test_hostile_bytecode_rejected);
    return UNITY_END();
}
