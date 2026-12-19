#include "jit/jit.h"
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
    "function fib(n: int) -> int:\n"
    "\tif n < 2:\n"
    "\t\treturn n\n"
    "\tend\n"
    "\treturn fib(n - 1) + fib(n - 2)\n"
    "end\n"
    "function main() -> void:\n"
    "\tprint(fib(20))\n"
    "end\n";

static void test_fib_differential_and_compiled(void) {
    RunResult jit = run_source_options(FIB, 1, 1);
    TEST_ASSERT_EQUAL_INT(0, jit.status);
    TEST_ASSERT_EQUAL_STRING("6765\n", jit.output);
#if defined(__x86_64__) && defined(__linux__)
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
    TEST_ASSERT_TRUE(jit.stats.jit_calls > 100);
#endif
    expect_differential(FIB);
}

static void test_threshold_and_no_jit(void) {
    const char *source =
        "function inc(n: int) -> int:\n"
        "\treturn n + 1\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..50:\n"
        "\t\ttotal = total + inc(i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    RunResult cold = run_source_options(source, 1, 100);
    RunResult off = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_STRING("1275\n", cold.output);
    TEST_ASSERT_EQUAL_UINT(0, cold.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT(0, off.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT(0, off.stats.jit_calls);
    expect_differential(source);
}

static void test_loops_float_bool_differential(void) {
    expect_differential(
        "function score(n: int) -> float:\n"
        "\tvar total: float = 0.0\n"
        "\tfor i: int in 0..n:\n"
        "\t\tif i % 3 == 0 and not false:\n"
        "\t\t\ttotal = total + 1.5\n"
        "\t\telif i % 3 == 1 or false:\n"
        "\t\t\ttotal = total - 0.25\n"
        "\t\telse:\n"
        "\t\t\ttotal = total * 1.0\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(score(30))\n"
        "\tprint(score(30) > 1.0)\n"
        "end\n");
}

static void test_int_div_mod_neg_differential(void) {
    expect_differential(
        "function calc(a: int, b: int) -> int:\n"
        "\treturn a / b * 10 + a % b - -b\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(calc(7, 2))\n"
        "\tprint(calc(-7, 2))\n"
        "\tprint((-9223372036854775807 - 1) % -1)\n"
        "end\n");
}

static void test_overflow_error_differential(void) {
    const char *source =
        "function boom(n: int) -> int:\n"
        "\treturn n + 1\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(boom(9223372036854775807))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "integer overflow"));
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "test.frey:2:"));
    expect_differential(source);
}

static void test_div_zero_error_differential(void) {
    expect_differential(
        "function div(a: int, b: int) -> int:\n"
        "\treturn a / b\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(div(1, 0))\n"
        "end\n");
    expect_differential(
        "function div(a: float, b: float) -> float:\n"
        "\treturn a / b\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(div(1.0, 0.0))\n"
        "end\n");
    expect_differential(
        "function mod(a: int, b: int) -> int:\n"
        "\treturn a % b\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(mod(1, 0))\n"
        "end\n");
}

static void test_recursion_limit_differential(void) {
    const char *source =
        "function f(n: int) -> int:\n"
        "\treturn f(n + 1)\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(f(0))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "recursion limit"));
    expect_differential(source);
}

static void test_mixed_jit_vm_calls(void) {
    /* hot() is JIT-eligible; label() uses strings and stays on the
       VM; each calls across the boundary. */
    const char *source =
        "function label(n: int) -> string:\n"
        "\tif n > 10:\n"
        "\t\treturn \"big\"\n"
        "\tend\n"
        "\treturn \"small\"\n"
        "end\n"
        "function hot(n: int) -> int:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..n:\n"
        "\t\ttotal = total + i\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(label(hot(5)))\n"
        "\tprint(hot(100))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_STRING("small\n4950\n", jit.output);
#if defined(__x86_64__) && defined(__linux__)
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
}

static void test_jit_calls_vm_callee(void) {
    /* A JIT-compiled function calling an unsupported (string)
       function through the helper fallback is impossible by
       signature, so use a scalar function whose body contains a
       builtin: it stays on the VM and is called from native code. */
    const char *source =
        "function traced(n: int) -> int:\n"
        "\tprint(n)\n"
        "\treturn n * 2\n"
        "end\n"
        "function caller(n: int) -> int:\n"
        "\treturn traced(n) + 1\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(caller(21))\n"
        "end\n";
    expect_differential(source);
}

static void test_generic_instantiation_jit(void) {
    const char *source =
        "function identity<T>(value: T) -> T:\n"
        "\treturn value\n"
        "end\n"
        "function main() -> void:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..200:\n"
        "\t\ttotal = total + identity<int>(i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 100);
    TEST_ASSERT_EQUAL_STRING("19900\n", jit.output);
#if defined(__x86_64__) && defined(__linux__)
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
}

static void test_eligibility_boundaries(void) {
    const char *source =
        "function scalar(n: int) -> int:\n"
        "\treturn n * 2\n"
        "end\n"
        "function heap(n: int) -> int:\n"
        "\tlet xs: int[] = [n]\n"
        "\treturn xs[0]\n"
        "end\n"
        "function text() -> string:\n"
        "\treturn \"x\"\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(scalar(1) + heap(2))\n"
        "\tprint(text())\n"
        "end\n";
    FreyaArena *arena = freya_arena_new();
    FreyaDiagList diags;
    FreyaLexResult lexed;
    FreyaParseResult parsed;
    FreyaCompiledProgram *compiled;
    size_t i;
    int scalar_ok = -1, heap_ok = -1, text_ok = -1;
    freya_diag_init(&diags);
    lexed = freya_lex(arena, source, strlen(source), &diags);
    parsed = freya_parse(arena, &lexed, &diags);
    TEST_ASSERT_TRUE(freya_check(arena, &parsed.program, &diags));
    compiled = freya_compile(arena, &parsed.program, &diags);
    TEST_ASSERT_NOT_NULL(compiled);
    for (i = 0; i < compiled->function_count; i++) {
        const char *name = compiled->functions[i].name;
        int ok = freya_jit_eligible(compiled, i, NULL);
        if (strcmp(name, "scalar") == 0) scalar_ok = ok;
        if (strcmp(name, "heap") == 0) heap_ok = ok;
        if (strcmp(name, "text") == 0) text_ok = ok;
    }
#if defined(__x86_64__) && defined(__linux__)
    TEST_ASSERT_EQUAL_INT(1, scalar_ok);
#else
    TEST_ASSERT_EQUAL_INT(0, scalar_ok);
#endif
    TEST_ASSERT_EQUAL_INT(0, heap_ok);
    TEST_ASSERT_EQUAL_INT(0, text_ok);
    freya_compiled_program_free(compiled);
    freya_arena_free(arena);
}

static void test_bitwise_shift_differential(void) {
    const char *source =
        "function mix(n: int) -> int:\n"
        "\tvar total: int = 0\n"
        "\tfor i: int in 0..n:\n"
        "\t\ttotal = total + ((i << 2) & 60) + (i >> 1) + (~i & 3)\n"
        "\t\ttotal = total | (i ^ 5)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(mix(50))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
#if defined(__x86_64__) && defined(__linux__)
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
    expect_differential(
        "function bad(n: int) -> int:\n"
        "\treturn 1 << n\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(bad(64))\n"
        "end\n");
    expect_differential(
        "function power(n: int) -> int:\n"
        "\treturn n ** 3 // 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(power(10))\n"
        "end\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_fib_differential_and_compiled);
    RUN_TEST(test_threshold_and_no_jit);
    RUN_TEST(test_loops_float_bool_differential);
    RUN_TEST(test_int_div_mod_neg_differential);
    RUN_TEST(test_overflow_error_differential);
    RUN_TEST(test_div_zero_error_differential);
    RUN_TEST(test_recursion_limit_differential);
    RUN_TEST(test_mixed_jit_vm_calls);
    RUN_TEST(test_jit_calls_vm_callee);
    RUN_TEST(test_generic_instantiation_jit);
    RUN_TEST(test_eligibility_boundaries);
    RUN_TEST(test_bitwise_shift_differential);
    return UNITY_END();
}
