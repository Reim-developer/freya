#include "unity.h"
#include "../test_util.h"

#include <math.h>
#include <string.h>

#include "machine/machine.h"

/* Regression: SIMD pattern kernels must return exactly the
   scalar semantics for every input, including NaN, overflow
   boundaries, and lengths around the dispatch minimums. The
   machine description is the pattern table the JIT
   consults, so its registers and calling conventions are
   pinned here too. */
void test_regression_058_machine_simd_kernels(void) {
    int64_t ints[64];
    double floats[64];
    size_t length;
    size_t i;
    for (i = 0; i < 64; i++) {
        ints[i] = (int64_t)i * 37 - 1000;
        floats[i] = (double)i * 0.5 - 10.0;
    }
    floats[63] = NAN;
    for (length = 0; length <= 64; length++) {
        int64_t value;
        int64_t sum = 0;
        int64_t expected = 0;
        for (value = -1100; value < 1400; value += 37) {
            TEST_ASSERT_EQUAL_INT(
                freya_kernel_contains_i64_fallback(ints, length,
                                                   value),
                freya_kernel_contains_i64(ints, length, value));
        }
        TEST_ASSERT_EQUAL_INT(
            freya_kernel_contains_f64_fallback(floats, length, 3.5),
            freya_kernel_contains_f64(floats, length, 3.5));
        TEST_ASSERT_EQUAL_INT(
            0, freya_kernel_contains_f64(floats, length, NAN));
        for (i = 0; i < length; i++) {
            expected += ints[i];
        }
        TEST_ASSERT_TRUE(freya_kernel_sum_i64_bounded(
            ints, length, 2000, &sum));
        TEST_ASSERT_TRUE(expected == sum);
    }
    /* The bounded proof refuses when a prefix could overflow,
       so the caller runs the checked scalar loop instead. */
    {
        int64_t big[2] = {INT64_MAX, 1};
        int64_t sum = 0;
        TEST_ASSERT_FALSE(
            freya_kernel_sum_i64_bounded(big, 2, INT64_MAX, &sum));
        TEST_ASSERT_FALSE(
            freya_kernel_sum_i64_bounded(ints, 64, 10, &sum));
    }
    /* Machine descriptions name the ABI the emitters use. */
    {
        const FreyaMachineDesc *x86 =
            freya_machine_desc_named("x86_64");
        const FreyaMachineDesc *arm =
            freya_machine_desc_named("arm64");
        TEST_ASSERT_NOT_NULL(x86);
        TEST_ASSERT_NOT_NULL(arm);
        TEST_ASSERT_EQUAL_STRING("rdi", x86->arg_registers_sysv[0]);
        TEST_ASSERT_EQUAL_STRING("rcx",
                                 x86->arg_registers_windows[0]);
        TEST_ASSERT_EQUAL_STRING("x0", arm->arg_registers_sysv[0]);
        TEST_ASSERT_EQUAL_INT(128, x86->simd_width_bits);
        TEST_ASSERT_EQUAL_INT(128, arm->simd_width_bits);
        TEST_ASSERT_NULL(freya_machine_desc_named("sparc"));
        TEST_ASSERT_NULL(freya_machine_select(
            FREYA_MACHINE_PATTERN_I64_CONTAINS, 4));
    }
    /* The VM recognizes the patterns in IR. */
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY END\n"
            "\tFOR IMMUTABLE VALUE i: integer IN 0..100:\n"
            "\t\txs.push(i)\n"
            "\tEND\n"
            "\tprint(xs.sum())\n"
            "\tprint(xs.contains(99))\n"
            "\tprint(xs.contains(100))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("4950\ntrue\nfalse\n",
                                 result.output);
    }
}
