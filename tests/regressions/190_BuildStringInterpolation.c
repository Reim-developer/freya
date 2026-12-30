#include <stdio.h>
#include <string.h>

#include "freya/jit.h"
#include "freya/value.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: string interpolation formatted every piece into
   its own string (snprintf for integers) and concatenated the
   pieces one at a time, so "word{i}-freya-{i}" paid several
   allocations and copies per evaluation and trailed the same
   f-string in Python. Interpolation with at most 64 pieces now
   evaluates each expression once in source order, keeps the
   values on the stack, and builds the result in one allocation
   with BUILD_STRING, formatting integers by hand straight into
   the buffer. The cases below lock what the fusion must not
   change: the integer extremes and sized kinds, width padding
   counted in codepoints, precision for float, f32, string, and
   character pieces, escaped braces and string escapes in the
   literal chunks, a NUL character formatting empty, the
   snapshot an early piece takes before a later piece mutates
   its source, evaluation order up to the first runtime error,
   an inlined leaf whose literal indexes relocate into the
   merged constant pool, and the unfused sequence past 64
   pieces. The allocation bound is the teeth: the unfused
   sequence allocates several strings per loop iteration and
   cannot meet it. */

static const char *FORMAT_SOURCE =
    "PRIVATE FUNCTION mutate(IMMUTABLE REFERENCE s: string) RETURNS IMMUTABLE VALUE integer:\n"
    "\tBIND \"changed\" TO s\n"
    "\tRETURN 7\n"
    "END FUNCTION mutate\n"
    "PRIVATE FUNCTION label(IMMUTABLE VALUE i: integer) RETURNS IMMUTABLE VALUE string:\n"
    "\tRETURN \"leaf-{i}-tail\"\n"
    "END FUNCTION label\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tIMMUTABLE VALUE VARIABLE lo: integer = 0 - 9223372036854775807 - 1\n"
    "\tIMMUTABLE VALUE VARIABLE hi: integer = 9223372036854775807\n"
    "\tprint(\"{lo} {hi} {18446744073709551615u64} {0u64}\")\n"
    "\tIMMUTABLE VALUE VARIABLE i32lo: i32 = 0i32 - 2147483647i32 - 1i32\n"
    "\tprint(\"{i32lo} {4294967295u32} {0i32} {0u32}\")\n"
    "\tprint(\"{9} {10} {99} {100} {999} {1000} {1000000} "
    "{0 - 1} {0 - 10} {0 - 100}\")\n"
    "\tIMMUTABLE VALUE VARIABLE neg: integer = 0 - 42\n"
    "\tprint(\"[{neg:6}] [{neg:2}] [{42:6}] [{42:0}]\")\n"
    "\tprint(\"{1.5f32} {1.5f32:8.2} {3.14159:.2} "
    "{3.14159:10.3} {0.0} {100.0}\")\n"
    "\tIMMUTABLE VALUE VARIABLE s: string = \"h\xc3\xa9llo\"\n"
    "\tprint(\"[{s:8}] [{s:.2}] [{s:8.2}] [{s:.0}] [{s:.99}]\")\n"
    "\tIMMUTABLE VALUE VARIABLE ch: character = '\xc3\xa9'\n"
    "\tprint(\"[{ch}] [{ch:3}] [{ch:.0}] [{ch:3.0}] [{ch:.1}]\")\n"
    "\tIMMUTABLE VALUE VARIABLE nul: character = \"\\0\" AT 0\n"
    "\tprint(\"[{nul}] {len(\"[{nul}]\")}\")\n"
    "\tprint(\"{TRUE} {FALSE} [{TRUE:7}] [{FALSE:7}]\")\n"
    "\tprint(\"esc\\n\\t\\\"\\\\ {{ }} {1 + 2}\")\n"
    "\tMUTABLE VALUE VARIABLE word: string = \"orig\"\n"
    "\tprint(\"{word}-{mutate(word)}-{word}\")\n"
    "\tprint(len(\"{1.5:.1000}\"))\n"
    "\tprint(len(\"{42:1000}\"))\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
    "\t\tBIND total + len(label(i)) TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "\tIMMUTABLE VALUE VARIABLE nested: string = \"x{1}y{2}z\"\n"
    "\tprint(\"{nested} [{nested:20}] [{nested:.3}]\")\n"
    "END FUNCTION main\n";

static const char *ORDER_SOURCE =
    "PRIVATE FUNCTION side(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tprint(\"side{x}\")\n"
    "\tRETURN x\n"
    "END FUNCTION side\n"
    "PRIVATE FUNCTION boom(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
    "\tprint(\"boom{x}\")\n"
    "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
    "\tRETURN xs AT x\n"
    "END FUNCTION boom\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tprint(\"{side(1)}-{side(2)}-{side(3)}\")\n"
    "\tprint(\"{side(1)}-{boom(5)}-{side(3)}\")\n"
    "END FUNCTION main\n";

static const char *LOOP_SOURCE =
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
    "\t\tBIND total + len(\"word{i}-freya-{i * 2}\") TO total\n"
    "\tEND\n"
    "\tprint(total)\n"
    "END FUNCTION main\n";

static void assert_same_as_vm(const char *source, int status) {
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(status, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
}

void test_regression_190_build_string_interpolation(void) {
    RunResult jit = run_source_options(FORMAT_SOURCE, 1, 1);
    RunResult vm = run_source_options(FORMAT_SOURCE, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "-9223372036854775808 9223372036854775807 "
        "18446744073709551615 0\n"
        "-2147483648 4294967295 0 0\n"
        "9 10 99 100 999 1000 1000000 -1 -10 -100\n"
        "[   -42] [-42] [    42] [42]\n"
        "1.5     1.50 3.14      3.142 0 100\n"
        "[   h\xc3\xa9llo] [h\xc3\xa9] [      h\xc3\xa9] [] "
        "[h\xc3\xa9llo]\n"
        "[\xc3\xa9] [  \xc3\xa9] [] [   ] [\xc3\xa9]\n"
        "[] 2\n"
        "true false [   true] [  false]\n"
        "esc\n\t\"\\ { }} 3\n"
        "orig-7-changed\n"
        "1002\n"
        "1000\n"
        "1190\n"
        "x1y2z [               x1y2z] [x1y]\n",
        jit.output);
    TEST_ASSERT_EQUAL_INT(vm.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    /* Main compiles on the general path with label inlined
       into it; a BUILD_STRING the general path declined would
       leave main on the VM. */
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "interpolation did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#else
    TEST_ASSERT_EQUAL_UINT(0, jit.stats.jit_compiled);
#endif

    /* Evaluation order and the first error are the unfused
       sequence's: side(3) after the failing piece never runs. */
    assert_same_as_vm(ORDER_SOURCE, 1);
    {
        RunResult order = run_source_options(ORDER_SOURCE, 1, 1);
        TEST_ASSERT_EQUAL_STRING("side1\nside2\nside3\n1-2-3\n"
                                 "side1\nboom5\n",
                                 order.output);
        TEST_ASSERT_NOT_NULL(strstr(
            order.diagnostics,
            "array index 5 is out of bounds for length 1"));
    }

    /* One allocation per fused interpolation: 1000 iterations
       stay far under the unfused sequence, which allocated a
       formatted string and a concatenation result per piece. */
    {
        size_t before = freya_runtime_total_allocations();
        RunResult loop = run_source_options(LOOP_SOURCE, 1, 1);
        size_t allocations =
            freya_runtime_total_allocations() - before;
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, loop.status,
                                      loop.diagnostics);
        TEST_ASSERT_EQUAL_STRING("17335\n", loop.output);
        TEST_ASSERT_TRUE_MESSAGE(
            allocations < 2000,
            "interpolation allocated per piece, not once");
    }
    assert_same_as_vm(LOOP_SOURCE, 0);

    /* Past 64 pieces the unfused sequence still builds the
       exact string. */
    {
        char source[8192];
        char expected[256];
        size_t at = 0;
        size_t out_at = 0;
        int i;
        at += (size_t)snprintf(
            source + at, sizeof source - at,
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(\"");
        for (i = 0; i < 70; i++) {
            at += (size_t)snprintf(source + at, sizeof source - at,
                                   "{%d}-", i);
            out_at += (size_t)snprintf(expected + out_at,
                                       sizeof expected - out_at,
                                       "%d-", i);
        }
        snprintf(source + at, sizeof source - at,
                 "end\")\nEND FUNCTION main\n");
        snprintf(expected + out_at, sizeof expected - out_at,
                 "end\n");
        {
            RunResult wide_jit = run_source_options(source, 1, 1);
            RunResult wide_vm = run_source_options(source, 0, 1);
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, wide_jit.status,
                                          wide_jit.diagnostics);
            TEST_ASSERT_EQUAL_STRING(expected, wide_jit.output);
            TEST_ASSERT_EQUAL_STRING(wide_vm.output,
                                     wide_jit.output);
        }
    }
}
