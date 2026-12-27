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
    "private function fib(n: integer) returns integer:\n"
    "\tif n < 2:\n"
    "\t\treturn n\n"
    "\tend\n"
    "\treturn fib(n - 1) + fib(n - 2)\n"
    "end\n"
    "private function main() returns void:\n"
    "\tprint(fib(20))\n"
    "end\n";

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
        "private function inc(n: integer) returns integer:\n"
        "\treturn n + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..50:\n"
        "\t\ttotal = total + inc(i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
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
        "private function score(n: integer) returns float:\n"
        "\tmutable variable total: float = 0.0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\tif i % 3 == 0 and not false:\n"
        "\t\t\ttotal = total + 1.5\n"
        "\t\telse if i % 3 == 1 or false:\n"
        "\t\t\ttotal = total - 0.25\n"
        "\t\telse:\n"
        "\t\t\ttotal = total * 1.0\n"
        "\t\tend\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(score(30))\n"
        "\tprint(score(30) > 1.0)\n"
        "end\n");
}

static void test_integer_div_mod_neg_differential(void) {
    expect_differential(
        "private function calc(a: integer, b: integer) returns integer:\n"
        "\treturn a / b * 10 + a % b - -b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(calc(7, 2))\n"
        "\tprint(calc(-7, 2))\n"
        "\tprint((-9223372036854775807 - 1) % -1)\n"
        "end\n");
}

static void test_overflow_error_differential(void) {
    const char *source =
        "private function boom(n: integer) returns integer:\n"
        "\treturn n + 1\n"
        "end\n"
        "private function main() returns void:\n"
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
        "private function div(a: integer, b: integer) returns integer:\n"
        "\treturn a / b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(div(1, 0))\n"
        "end\n");
    expect_differential(
        "private function div(a: float, b: float) returns float:\n"
        "\treturn a / b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(div(1.0, 0.0))\n"
        "end\n");
    expect_differential(
        "private function mod(a: integer, b: integer) returns integer:\n"
        "\treturn a % b\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(mod(1, 0))\n"
        "end\n");
}

static void test_recursion_limit_differential(void) {
    const char *source =
        "private function f(n: integer) returns integer:\n"
        "\treturn f(n + 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(0))\n"
        "end\n";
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
        "private function down(n: integer) returns integer:\n"
        "\tif n == 0:\n"
        "\t\treturn 0\n"
        "\tend\n"
        "\treturn down(n - 1) + 1\n"
        "end\n"
        "private function even(n: integer) returns boolean:\n"
        "\tif n == 0:\n"
        "\t\treturn true\n"
        "\tend\n"
        "\treturn odd(n - 1)\n"
        "end\n"
        "private function odd(n: integer) returns boolean:\n"
        "\tif n == 0:\n"
        "\t\treturn false\n"
        "\tend\n"
        "\treturn even(n - 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(down(200))\n"
        "\tprint(even(200))\n"
        "\tprint(odd(201))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT(0, jit.status);
    TEST_ASSERT_EQUAL_STRING("200\ntrue\ntrue\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_calls > 500);
#endif
    expect_differential(source);
    /* Exact depth boundary and overflow inside a direct chain. */
    expect_differential(
        "private function down(n: integer) returns integer:\n"
        "\tif n == 0:\n"
        "\t\treturn 0\n"
        "\tend\n"
        "\treturn down(n - 1) + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(down(253))\n"
        "end\n");
    expect_differential(
        "private function down(n: integer) returns integer:\n"
        "\tif n == 0:\n"
        "\t\treturn 0\n"
        "\tend\n"
        "\treturn down(n - 1) + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(down(254))\n"
        "end\n");
    expect_differential(
        "private function boom(n: integer) returns integer:\n"
        "\tif n == 0:\n"
        "\t\treturn 9223372036854775807 + 1\n"
        "\tend\n"
        "\treturn boom(n - 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom(50))\n"
        "end\n");
}

static void test_scalar_peephole_differential(void) {
    /* Constant-operand, compare-jump, result-store, and hot-local
       update fusions must keep values and diagnostics identical. */
    expect_differential(
        "private function calc(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < n:\n"
        "\t\ttotal = total + i * 3 - i % 7 + i / 2\n"
        "\t\ttotal = total & 4095 | 16 ^ 5\n"
        "\t\ttotal = total << 2 >> 1\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(calc(100))\n"
        "\tprint(calc(0))\n"
        "end\n");
    expect_differential(
        "private function check(n: integer) returns integer:\n"
        "\tif n == 3:\n"
        "\t\treturn 1\n"
        "\tend\n"
        "\tif n != 3 and n <= 10 and n >= 0:\n"
        "\t\treturn 2\n"
        "\tend\n"
        "\tif n > 10 or n < 0:\n"
        "\t\treturn 3\n"
        "\tend\n"
        "\treturn 4\n"
        "end\n"
        "private function fcheck(x: float) returns integer:\n"
        "\tif x == 1.5:\n"
        "\t\treturn 1\n"
        "\tend\n"
        "\tif x != 1.5 and x < 2.0 and x <= 2.0:\n"
        "\t\treturn 2\n"
        "\tend\n"
        "\tif x > 2.0 or x >= 2.0:\n"
        "\t\treturn 3\n"
        "\tend\n"
        "\treturn 4\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(check(3))\n"
        "\tprint(check(5))\n"
        "\tprint(check(50))\n"
        "\tprint(fcheck(1.5))\n"
        "\tprint(fcheck(1.0))\n"
        "\tprint(fcheck(3.0))\n"
        "\tmutable variable big: float = 1e308\n"
        "\tmutable variable inf: float = big * 10.0\n"
        "\tprint(fcheck(inf - inf))\n"
        "end\n");
    /* Fused overflow, shift, and hot-update diagnostics. */
    expect_differential(
        "private function boom(n: integer) returns integer:\n"
        "\treturn n * 9223372036854775807\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom(2))\n"
        "end\n");
    expect_differential(
        "private function boom(n: integer) returns integer:\n"
        "\tmutable variable total: integer = n\n"
        "\ttotal = total + 9223372036854775807\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom(1))\n"
        "end\n");
    expect_differential(
        "private function boom(n: integer) returns integer:\n"
        "\treturn n << 64\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom(1))\n"
        "end\n");
    expect_differential(
        "private function boom(n: integer) returns integer:\n"
        "\treturn n % 0\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom(1))\n"
        "end\n");
}

static void test_index_load_fast_path_differential(void) {
    expect_differential(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function work(n: integer) returns integer:\n"
        "\tvariable values: integer[] = [10, 20, 30, 40]\n"
        "\tvariable words: string[] = [\"a\", \"bb\", \"ccc\"]\n"
        "\tvariable points: Point[] = [new Point(x: 1, y: 2)]\n"
        "\tvariable nested: integer[][] = [[1, 2], [3]]\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < n:\n"
        "\t\ttotal = total + values[i % 4] + len(words[i % 3])\n"
        "\t\ttotal = total + points[0].x + nested[0][1]\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(\"hello\"[1])\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(work(50))\n"
        "end\n");
    expect_differential(
        "private function main() returns void:\n"
        "\tvariable values: integer[] = [1, 2, 3]\n"
        "\tprint(values[5])\n"
        "end\n");
    expect_differential(
        "private function main() returns void:\n"
        "\tvariable values: integer[] = [1, 2, 3]\n"
        "\tprint(values[-1])\n"
        "end\n");
}

static void test_general_peephole_differential(void) {
    /* Constant-operand, compare-jump, and local-update fusions in
       general code, including sized-numeric and string fallbacks
       through the kind check. */
    expect_differential(
        "private function work(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable i: integer = 0\n"
        "\tmutable variable small: i32 = 1\n"
        "\tmutable variable text: string = \"x\"\n"
        "\twhile i < n:\n"
        "\t\ttotal = total + i * 3 - i % 7\n"
        "\t\tif total > 1000:\n"
        "\t\t\ttotal = total - 500\n"
        "\t\tend\n"
        "\t\tsmall = small + 1\n"
        "\t\ttext = text + \"y\"\n"
        "\t\tif len(text) > 10:\n"
        "\t\t\ttext = \"x\"\n"
        "\t\tend\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(text)\n"
        "\treturn total + integer(small)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(work(100))\n"
        "end\n");
    expect_differential(
        "private function work(x: float) returns string:\n"
        "\tif x < 1.5:\n"
        "\t\treturn \"low\"\n"
        "\tend\n"
        "\tif x >= 1.5:\n"
        "\t\treturn \"high\"\n"
        "\tend\n"
        "\treturn \"nan\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable big: float = 1e308\n"
        "\tmutable variable inf: float = big * 10.0\n"
        "\tprint(work(1.0))\n"
        "\tprint(work(2.0))\n"
        "\tprint(work(inf - inf))\n"
        "end\n");
    expect_differential(
        "private function work(n: integer) returns integer:\n"
        "\tmutable variable total: integer = n\n"
        "\ttotal = total + 9223372036854775807\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(work(1))\n"
        "end\n");
}

static void test_mixed_jit_vm_calls(void) {
    /* hot() compiles on the scalar path; label() uses strings and
       compiles on the general path; each calls across the boundary. */
    const char *source =
        "private function label(n: integer) returns string:\n"
        "\tif n > 10:\n"
        "\t\treturn \"big\"\n"
        "\tend\n"
        "\treturn \"small\"\n"
        "end\n"
        "private function hot(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\ttotal = total + i\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(label(hot(5)))\n"
        "\tprint(hot(100))\n"
        "end\n";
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
        "private function traced(n: integer) returns integer:\n"
        "\tprint(n)\n"
        "\treturn n * 2\n"
        "end\n"
        "private function caller(n: integer) returns integer:\n"
        "\treturn traced(n) + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(caller(21))\n"
        "end\n";
    expect_differential(source);
}

static void test_generic_instantiation_jit(void) {
    const char *source =
        "import std::typing from std as typing\n" "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
        "\treturn value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..200:\n"
        "\t\ttotal = total + identity<integer>(i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 100);
    TEST_ASSERT_EQUAL_STRING("19900\n", jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
}

static void test_eligibility_boundaries(void) {
    const char *source =
        "private function scalar(n: integer) returns integer:\n"
        "\treturn n * 2\n"
        "end\n"
        "private function heap(n: integer) returns integer:\n"
        "\tvariable xs: integer[] = [n]\n"
        "\treturn xs[0]\n"
        "end\n"
        "private function text() returns string:\n"
        "\treturn \"x\"\n"
        "end\n"
        "private generator function gen(n: integer) returns Iterator<integer>:\n"
        "\tyield n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(scalar(1) + heap(2))\n"
        "\tprint(text())\n"
        "\tprint(gen(3).sum())\n"
        "end\n";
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
        "private function scalar(n: integer) returns integer:\n"
        "\treturn n + 1\n"
        "end\n"
        "private function heap(n: integer) returns string:\n"
        "\treturn \"v{n}\"\n"
        "end\n"
        "private generator function gen(n: integer) returns Iterator<integer>:\n"
        "\tyield n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(scalar(1))\n"
        "\tprint(heap(2))\n"
        "\tprint(gen(3).sum())\n"
        "end\n";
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
        "private function mix(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\ttotal = total + ((i << 2) & 60) + (i >> 1) + (~i & 3)\n"
        "\t\ttotal = total | (i ^ 5)\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(mix(50))\n"
        "end\n";
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE(jit.stats.jit_compiled >= 1);
#endif
    expect_differential(source);
    expect_differential(
        "private function bad(n: integer) returns integer:\n"
        "\treturn 1 << n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(bad(64))\n"
        "end\n");
    expect_differential(
        "private function power(n: integer) returns integer:\n"
        "\treturn n ** 3 div 2\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(power(10))\n"
        "end\n");
}

/* Heap differential: forced JIT must agree with the VM and the heap
   functions must actually compile (main plus at least one more
   function), never silently fall back. */
static void expect_heap_differential(const char *source) {
    RunResult jit = run_source_options(source, 1, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 2,
                             "heap functions did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 2);
#endif
    expect_differential(source);
}

static void test_heap_strings_arrays_structs_tuples(void) {
    expect_heap_differential(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field label: string\n"
        "end\n"
        "private function describe(p: Point, scale: integer) returns string:\n"
        "\tmutable variable points: Point[] = [p, new Point( x: p.x * scale, "
        "label: p.label + \"!\" )]\n"
        "\tvariable pair: (integer, string) = (points[1].x, points[1].label)\n"
        "\tpoints[0].x = pair.0 + 1\n"
        "\treturn \"{pair.1}:{points[0].x}:{len(points)}\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(describe(new Point(x: 3, label: \"p\"), 4))\n"
        "\tprint(\"ab\" * 3 + \"c\"[0..1])\n"
        "end\n");
}

static void test_heap_enums_option_result_propagation(void) {
    expect_heap_differential(
        "private enumeration Shape:\n"
        "\tCircle(float)\n"
        "\tRect((float, float))\n"
        "\tUnit\n"
        "end\n"
        "private function area(shape: Shape) returns float:\n"
        "\tmatch shape:\n"
        "\t\tcase Shape::Circle(r):\n"
        "\t\t\treturn 3.0 * r * r\n"
        "\t\tend\n"
        "\t\tcase Shape::Rect(pair):\n"
        "\t\t\treturn pair.0 * pair.1\n"
        "\t\tend\n"
        "\t\tcase Shape::Unit:\n"
        "\t\t\treturn 1.0\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function half(n: integer) returns Result<integer, string>:\n"
        "\tif n % 2 == 1:\n"
        "\t\treturn Failure(\"odd\")\n"
        "\tend\n"
        "\treturn Success(n / 2)\n"
        "end\n"
        "private function quarter(n: integer) returns Result<integer, string>:\n"
        "\tvariable h: integer = half(n) otherwise error\n"
        "\treturn half(h)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(area(Shape::Circle(2.0)))\n"
        "\tprint(area(Shape::Rect((2.0, 5.0))))\n"
        "\tprint(area(Shape::Unit))\n"
        "\tprint(quarter(20).value_or(-1))\n"
        "\tprint(quarter(6).value_or(-1))\n"
        "\tvariable maybe: Option<string> = Some(\"x\")\n"
        "\tprint(maybe.map(anonymous function (s: string) returns string => s + s)"
        ".value_or(\"?\"))\n"
        "end\n");
}

static void test_heap_maps_sets(void) {
    expect_heap_differential(
        "private function tally(words: string[]) returns Map<string, integer>:\n"
        "\tmutable variable counts: Map<string, integer> = Map<string, integer> { }\n"
        "\tfor word: string in words:\n"
        "\t\tcounts.insert(word, counts.get(word).value_or(0) + 1)\n"
        "\tend\n"
        "\treturn counts\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable counts: Map<string, integer> = "
        "tally([\"a\", \"b\", \"a\", \"c\", \"b\", \"a\"])\n"
        "\tprint(counts[\"a\"])\n"
        "\tprint(counts[\"b\"])\n"
        "\tprint(len(counts))\n"
        "\tmutable variable seen: Set<integer> = Set<integer> { 1, 2, 3 }\n"
        "\tprint(seen.add(2))\n"
        "\tprint(seen.add(4))\n"
        "\tprint(4 in seen)\n"
        "\tprint(\"a\" in counts)\n"
        "end\n");
}

static void test_heap_closures_cells(void) {
    expect_heap_differential(
        "private function make_counter(start: integer) returns Function() returns integer:\n"
        "\tmutable variable count: integer = start\n"
        "\treturn anonymous function [capture count] () returns integer:\n"
        "\t\tcount += 1\n"
        "\t\treturn count\n"
        "\tend\n"
        "end\n"
        "private function apply(f: Function(string) returns string, value: string) "
        "returns string:\n"
        "\treturn f(value)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable counter: Function() returns integer = make_counter(40)\n"
        "\tprint(counter())\n"
        "\tprint(counter())\n"
        "\tmutable variable suffix: string = \"!\"\n"
        "\tprint(apply(anonymous function [capture suffix] (s: string) returns string => s + suffix, \"hi\"))\n"
        "\tsuffix = \"?\"\n"
        "\tprint(apply(anonymous function [capture suffix] (s: string) returns string => s + suffix, \"hi\"))\n"
        "end\n");
}

static void test_heap_methods_writeback(void) {
    expect_heap_differential(
        "private structure Counter:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function bump(mutable variable self: Counter, by: integer) returns integer:\n"
        "\t\tself.value = self.value + by\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable counter: Counter = new Counter(value: 10)\n"
        "\tprint(counter.bump(5))\n"
        "\tprint(counter.value)\n"
        "\tmutable variable xs: integer[] = [3, 1, 2]\n"
        "\txs.push(4)\n"
        "\txs.sort()\n"
        "\tprint(xs[0] + xs[3])\n"
        "\tprint(xs.pop().value_or(-1))\n"
        "\tprint(len(xs))\n"
        "end\n");
}

static void test_heap_adapters_core_methods(void) {
    expect_heap_differential(
        "private function pipeline(values: integer[]) returns integer:\n"
        "\treturn values.map(anonymous function (x: integer) returns integer => x * x)\n"
        "\t\t.filter(anonymous function (x: integer) returns boolean => x % 2 == 0)\n"
        "\t\t.fold(0, anonymous function (acc: integer, x: integer) returns integer => acc + x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(pipeline([1, 2, 3, 4, 5, 6]))\n"
        "\tprint((0..100).take(4).sum())\n"
        "\tprint([\"a\", \"b\"].enumerate().collect()[1].second)\n"
        "\tprint([\"x\", \"y\"].zip([10, 20]).collect()[1].second)\n"
        "\tprint(\"  Freya  \".trim().upper())\n"
        "\tprint(\"a,b,c\".split(\",\")[1])\n"
        "\tprint([\"1\", \"2\", \"3\"].join(\"-\"))\n"
        "end\n");
}

static void test_heap_builtins_std_json(void) {
    expect_heap_differential(
        "import std::json from std as json\n"
        "import std::random from std as random\n"
        "private function render(n: integer) returns string:\n"
        "\tvariable text: string = \"{n}\"\n"
        "\tmatch json::parse(\"[1, 2]\"):\n"
        "\t\tcase Success(value):\n"
        "\t\t\treturn text + json::stringify(value)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\treturn message\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(render(7))\n"
        "\tprint(len(\"freya\") + integer(2.9))\n"
        "\tprint(abs(-3) + max(1, 9))\n"
        "\trandom::seed(42)\n"
        "\tprint(random::integer(1, 100))\n"
        "end\n");
}

static void test_heap_sized_character_range_slice(void) {
    expect_heap_differential(
        "private function mix(a: i32, b: u64) returns string:\n"
        "\tvariable c: character = \"x\"[0]\n"
        "\tvariable r: range = 2..5\n"
        "\tmutable variable total: u64 = b + 1u64\n"
        "\tfor i: integer in r:\n"
        "\t\ttotal = total + u64(i)\n"
        "\tend\n"
        "\treturn \"{a + 1i32}:{total}:{c}:{3 in r}\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(mix(41i32, 10u64))\n"
        "\tprint(2 ** 10)\n"
        "\tprint(-7 div 2)\n"
        "\tprint(2.0 ** 0.5 > 1.4)\n"
        "\tprint(\"hello\"[1..4])\n"
        "\tprint([1, 2, 3, 4][1..3][1])\n"
        "\tprint(\"ell\" in \"hello\")\n"
        "\tprint(0.1f32 + 0.2f32)\n"
        "end\n");
}

static void test_heap_generator_callee(void) {
    /* The generator body and the heap function it calls both
       compile; pulling through adapters from native code keeps
       one depth limit and ownership discipline. */
    expect_heap_differential(
        "private function label(n: integer) returns string:\n"
        "\treturn \"v{n}\"\n"
        "end\n"
        "private generator function labels(limit: integer) returns Iterator<string>:\n"
        "\tfor i: integer in 0..limit:\n"
        "\t\tyield label(i)\n"
        "\tend\n"
        "end\n"
        "private function collect_labels(limit: integer) returns string:\n"
        "\treturn labels(limit).collect().join(\",\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(collect_labels(4))\n"
        "end\n");
}

static void test_heap_error_differential(void) {
    expect_differential(
        "private function boom(xs: integer[]) returns integer:\n"
        "\tvariable kept: string = \"kept\" + \"!\"\n"
        "\treturn xs[9] + len(kept)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom([1]))\n"
        "end\n");
    expect_differential(
        "private function deep(n: integer) returns string:\n"
        "\tvariable xs: string[] = [\"x{n}\"]\n"
        "\treturn deep(n + 1) + xs[0]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(deep(0))\n"
        "end\n");
    expect_differential(
        "private function check(n: integer) returns integer:\n"
        "\tassert(n > 0, \"must be positive\")\n"
        "\treturn n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(check(-1))\n"
        "end\n");
    expect_differential(
        "private function main() returns void:\n"
        "\tvariable xs: integer[] = [1]\n"
        "\txs[9] = 2\n"
        "end\n");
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
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function churn(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\tmutable variable nodes: Node[] = [new Node(items: [], value: i)]\n"
        "\t\tnodes[0].items = nodes\n"
        "\t\ttotal = total + nodes[0].items[0].value\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(churn(2000))\n"
        "end\n",
        "1999000\n");
}

static void test_jit_gc_reachable_cycle_in_native_frame(void) {
    expect_jit_gc_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function probe(keep: Node[], n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\tmutable variable drop: Node[] = [new Node(items: [], value: i)]\n"
        "\t\tdrop[0].items = drop\n"
        "\t\ttotal = total + keep[0].items[0].value\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable keep: Node[] = [new Node(items: [], value: 3)]\n"
        "\tkeep[0].items = keep\n"
        "\tprint(probe(keep, 500))\n"
        "\tprint(keep[0].items[0].items[0].value)\n"
        "end\n",
        "1500\n3\n");
}

static void test_jit_gc_closure_array_cycle(void) {
    /* A closure capturing an array that contains the closure. */
    expect_jit_gc_no_leak(
        "private function make() returns Function() returns integer:\n"
        "\tmutable variable holder: (Function() returns integer)[] = []\n"
        "\tvariable f: Function() returns integer = anonymous function [capture holder] () returns integer => len(holder)\n"
        "\tholder.push(f)\n"
        "\treturn f\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..200:\n"
        "\t\tvariable f: Function() returns integer = make()\n"
        "\t\ttotal = total + f()\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "200\n");
}

static void test_jit_gc_map_value_cycle(void) {
    expect_jit_gc_no_leak(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function build(n: integer) returns integer:\n"
        "\tmutable variable table: Map<string, Node[]> = "
        "Map<string, Node[]> { }\n"
        "\tmutable variable nodes: Node[] = [new Node(items: [], value: n)]\n"
        "\tnodes[0].items = nodes\n"
        "\ttable.insert(\"self\", nodes)\n"
        "\treturn table[\"self\"][0].items[0].value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..500:\n"
        "\t\ttotal = total + build(i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "124750\n");
}

static void test_jit_gc_error_with_live_cycle(void) {
    size_t baseline = freya_runtime_live_objects();
    size_t previous = freya_gc_set_root_threshold(1);
    RunResult jit = run_source_options(
        "private structure Node:\n"
        "\tpublic field items: Node[]\n"
        "\tpublic field value: integer\n"
        "end\n"
        "private function boom(n: integer) returns integer:\n"
        "\tmutable variable nodes: Node[] = [new Node(items: [], value: n)]\n"
        "\tnodes[0].items = nodes\n"
        "\tvariable xs: integer[] = [nodes[0].value]\n"
        "\treturn xs[9]\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(boom(1))\n"
        "end\n",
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
        "private function heap(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..n:\n"
        "\t\tvariable xs: integer[] = [i]\n"
        "\t\ttotal = total + xs[0]\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(heap(3))\n"
        "end\n";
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
        "private function clamp_step(n: integer) returns integer:\n"
        "\tmutable variable adjusted: integer = n\n"
        "\tif adjusted > 10:\n"
        "\t\treturn 10\n"
        "\telse if adjusted < 0:\n"
        "\t\treturn 0\n"
        "\tend\n"
        "\tadjusted += 1\n"
        "\treturn adjusted\n"
        "end\n"
        "private function work(n: integer) returns integer:\n"
        "\tmutable variable total: integer = 0\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < n:\n"
        "\t\ttotal += clamp_step(i - 5)\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(work(100))\n"
        "end\n");
    expect_differential(
        "private function bump(n: integer) returns integer:\n"
        "\treturn n + 1\n"
        "end\n"
        "private function work(n: integer) returns integer:\n"
        "\tmutable variable total: integer = n\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 3:\n"
        "\t\ttotal = bump(total)\n"
        "\t\ti += 1\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(work(9223372036854775806))\n"
        "end\n");
    expect_differential(
        "private function leaf(n: integer) returns integer:\n"
        "\treturn n + 1\n"
        "end\n"
        "private function dive(n: integer) returns integer:\n"
        "\tif n == 0:\n"
        "\t\treturn leaf(n)\n"
        "\tend\n"
        "\treturn dive(n - 1) + leaf(n)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(dive(300))\n"
        "end\n");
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
