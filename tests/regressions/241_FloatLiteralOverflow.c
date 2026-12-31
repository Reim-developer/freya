#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: a decimal float literal that rounds to
   infinity was silently accepted as inf, while the same
   magnitude with an f32 suffix was diagnosed only when the
   binary64 value stayed finite (1e309f32 slipped through,
   and a value just below the binary32 overflow threshold
   was rejected by double rounding through binary64).
   Overflow is now one plain E0106 diagnostic in every
   context a literal can appear. The boundary contract is
   round-to-nearest: a literal that rounds to the largest
   finite value is accepted, subnormal results are kept,
   and a literal below half the smallest subnormal rounds
   to zero. */

static void expect_overflow(const char *source,
                            const char *needle) {
    int jit;
    for (jit = 0; jit <= 1; jit++) {
        RunResult result = run_source_options(source, jit, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("", result.output);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "error[E0106]"),
            result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, needle),
            result.diagnostics);
    }
}

void test_regression_241_float_literal_overflow(void) {
    static const char *const float_overflow[] = {
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1e309)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(-1e309)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1.7976931348623159e308)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1E+309)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(10e308)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1e999999)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: float = 1e309\n"
        "\tprint(x)\nEND FUNCTION main\n",
        "PRIVATE IMMUTABLE VALUE CONSTANT LIMIT: float = 1e309\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(LIMIT)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: float = 1e309) "
        "RETURNS IMMUTABLE VALUE float:\n"
        "\tRETURN x\nEND FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f())\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"{1e309}\")\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH 1.0:\n"
        "\t\tCASE 1e309:\n"
        "\t\t\tprint(1)\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\nEND FUNCTION main\n",
        "PUBLIC ANNOTATION Scale(target = FUNCTION, "
        "retention = source, repeatable = FALSE):\n"
        "\tIMMUTABLE VALUE factor: float = 1e309\n"
        "END ANNOTATION Scale\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\nEND FUNCTION main\n",
        "PUBLIC ANNOTATION Scale(target = FUNCTION, "
        "retention = source, repeatable = FALSE):\n"
        "\tIMMUTABLE VALUE factor: float\n"
        "END ANNOTATION Scale\n"
        "ANNOTATIONS\n"
        "\tScale(factor = -1e309)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\nEND FUNCTION main\n",
    };
    static const char *const f32_overflow[] = {
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(3.4028236e38f32)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1e39f32)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1e309f32)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(-1e309f32)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: f32 = 1e39f32\n"
        "\tprint(x)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: float = 1e39f32\n"
        "\tprint(x)\nEND FUNCTION main\n",
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: f32 = -1e39f32) "
        "RETURNS IMMUTABLE VALUE f32:\n"
        "\tRETURN x\nEND FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f())\nEND FUNCTION main\n",
    };
    size_t i;
    for (i = 0;
         i < sizeof float_overflow / sizeof float_overflow[0];
         i++) {
        expect_overflow(float_overflow[i],
                        "float literal is out of range");
    }
    for (i = 0; i < sizeof f32_overflow / sizeof f32_overflow[0];
         i++) {
        expect_overflow(f32_overflow[i],
                        "f32 literal is out of range");
    }

    /* A long digit string overflows the same way; the
       exponent is not the only route past the range. */
    {
        char source[1024];
        char *at = source;
        int digit;
        at += sprintf(at,
                      "PRIVATE FUNCTION main() RETURNS "
                      "IMMUTABLE VALUE void:\n\tprint(");
        for (digit = 0; digit < 400; digit++) {
            *at++ = '9';
        }
        sprintf(at, ".0)\nEND FUNCTION main\n");
        expect_overflow(source, "float literal is out of range");
    }

    /* The annotation does not retarget a plain literal: a
       plain float literal in an f32 binding is a type error,
       never a silent narrowing, and a finite plain literal
       past the f32 range is not an overflow diagnostic. */
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tIMMUTABLE VALUE VARIABLE x: f32 = 1e39\n"
            "\tprint(x)\nEND FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "expected f32"),
            result.diagnostics);
        TEST_ASSERT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0106"),
            result.diagnostics);
    }

    /* An invalid suffix is the one diagnostic for the
       literal; the range check does not cascade behind it. */
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(1e309f64)\nEND FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics,
                   "invalid numeric literal suffix"),
            result.diagnostics);
        TEST_ASSERT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0106"),
            result.diagnostics);
    }

    /* Boundary values run identically on the VM and the
       JIT: exact maxima, a spelling above the maximum that
       still rounds to it, the smallest normals, the largest
       subnormals, the smallest subnormals, spellings just
       above and below half the smallest subnormal, gradual
       underflow to zero, and a zero mantissa with a huge
       exponent. */
    {
        const char *source =
            "PRIVATE FUNCTION boundaries() RETURNS IMMUTABLE "
            "VALUE integer:\n"
            "\tMUTABLE VALUE VARIABLE seen: integer = 0\n"
            "\tFOR IMMUTABLE VALUE i: integer IN 0..3:\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "1.7976931348623157e308 EQUAL "
            "1.7976931348623158e308 OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "2.2250738585072014e-308 GREATER THAN "
            "2.2250738585072009e-308 OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "2.2250738585072009e-308 GREATER THAN 0.0 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN 5e-324 EQUAL "
            "4.9406564584124654e-324 OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "2.4703282292062328e-324 EQUAL 5e-324 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "2.4703282292062327e-324 EQUAL 0.0 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN 1e-400 EQUAL 0.0 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN 0e999999 EQUAL 0.0 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "3.4028235e38f32 EQUAL "
            "3.4028235677973366e38f32 OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "1.17549435e-38f32 GREATER THAN "
            "1.1754942e-38f32 OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "1.4e-45f32 EQUAL 7.006492321624086e-46f32 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "7.006492321624085e-46f32 EQUAL 0f32 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN 1e-50f32 EQUAL 0f32 "
            "OTHERWISE 0) TO seen\n"
            "\t\tBIND seen + (CHOOSE 1 WHEN "
            "0.0e999999f32 EQUAL 0f32 OTHERWISE 0) TO seen\n"
            "\tEND\n"
            "\tRETURN seen\n"
            "END FUNCTION boundaries\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE "
            "void:\n"
            "\tprint(boundaries())\n"
            "END FUNCTION main\n";
        RunResult plain = run_source_options(source, 0, 1);
        RunResult jit = run_source_options(source, 1, 1);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, plain.status,
                                      plain.diagnostics);
        TEST_ASSERT_EQUAL_STRING("42\n", plain.output);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                      jit.diagnostics);
        TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
        TEST_ASSERT_EQUAL_STRING("", jit.diagnostics);
#if FREYA_JIT_SUPPORTED
        TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                                 "boundary helper did not compile");
#endif
        TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_compiled);
    }
}
