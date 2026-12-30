#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_sized_literals_and_arithmetic(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: i32 = 40i32\n"
        "\tIMMUTABLE VALUE VARIABLE b: u32 = 4294967295u32\n"
        "\tIMMUTABLE VALUE VARIABLE c: u64 = 18446744073709551615u64\n"
        "\tIMMUTABLE VALUE VARIABLE d: f32 = 1.5f32\n"
        "\tprint(a + 2i32)\n"
        "\tprint(b - 1u32)\n"
        "\tprint(c / 3u64)\n"
        "\tprint(d * 2f32)\n"
        "\tprint(-2147483648i32)\n"
        "\tprint(0.1f32 + 0.2f32)\n"
        "\tprint(7i32 % 3i32)\n"
        "\tprint(2u64 ** 63u64)\n"
        "\tprint(1u32 << 31)\n"
        "\tprint(-8i32 >> 2)\n"
        "\tprint(2147483648u32 >> 1u32)\n"
        "\tprint(~0u32)\n"
        "\tprint(5i32 LESS THAN 6i32)\n"
        "\tprint(c EQUAL 18446744073709551615u64)\n"
        "END FUNCTION main\n",
        "42\n4294967294\n6148914691236517205\n3\n-2147483648\n"
        "0.300000012\n1\n9223372036854775808\n2147483648\n-2\n"
        "1073741824\n4294967295\ntrue\ntrue\n");
}

static void test_no_implicit_conversion(void) {
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE a: i32 = 1\n"
    	"END FUNCTION main\n",
                 "expected i32, found integer");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1i32 + 1)\n"
    	"END FUNCTION main\n",
                 "same type");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1f32 + 1.0)\n"
    	"END FUNCTION main\n",
                 "same type");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(-1u32)\n"
    	"END FUNCTION main\n",
                 "unsigned values have no negation");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1i64)\n"
    	"END FUNCTION main\n",
                 "invalid numeric literal suffix");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(2147483648i32)\n"
    	"END FUNCTION main\n",
                 "integer literal is too large for its type");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(18446744073709551616u64)\n"
    	"END FUNCTION main\n",
                 "integer literal is too large for its type");
}

static void test_checked_overflow_per_type(void) {
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(2147483647i32 + 1i32)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(4294967295u32 + 1u32)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(18446744073709551615u64 + 1u64)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(0u32 - 1u32)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(65536u32 * 65536u32)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE a: i32 = -2147483648i32\n"
    	"\tprint(a / -1i32)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE a: i32 = -2147483648i32\n"
    	"\tprint(-a)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(2i32 ** 31i32)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1i32 << 32)\n"
    	"END FUNCTION main\n",
                 "shift count out of range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1u64 / 0u64)\n"
    	"END FUNCTION main\n",
                 "division by zero");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(abs(-2147483648i32))\n"
    	"END FUNCTION main\n",
                 "integer overflow");
}

static void test_wrapping_and_conversions(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(2147483647i32.wrapping_add(1i32))\n"
        "\tprint(0u64.wrapping_sub(1u64))\n"
        "\tprint(65536u32.wrapping_mul(65536u32))\n"
        "\tprint((42 AS i32))\n"
        "\tprint((42i32 AS u64))\n"
        "\tprint((42u32 AS integer))\n"
        "\tprint((0.5 AS f32))\n"
        "\tprint((1.5f32 AS float))\n"
        "\tprint((-2.9 AS integer))\n"
        "\tprint((-0.5 AS u32))\n"
        "END FUNCTION main\n",
        "-2147483648\n18446744073709551615\n0\n42\n42\n42\n0.5\n"
        "1.5\n-2\n0\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint((3000000000 AS i32))\n"
    	"END FUNCTION main\n",
                 "out of i32 range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint((-1 AS u32))\n"
    	"END FUNCTION main\n",
                 "out of u32 range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint((18446744073709551615u64 AS integer))\n"
    	"END FUNCTION main\n",
                 "out of integer range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint((1.0 / 0.0 AS i32))\n"
    	"END FUNCTION main\n",
                 "division by zero");
}

static void test_parse_and_core(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"42\".parse_i32().value_or(0i32))\n"
        "\tprint(\"-1\".parse_u32().is_failure())\n"
        "\tprint(\"18446744073709551615\".parse_u64().value_or(0u64))\n"
        "\tprint(\"18446744073709551616\".parse_u64().is_failure())\n"
        "\tprint(\"1.5\".parse_f32().value_or(0f32))\n"
        "\tprint(min(3i32, 2i32))\n"
        "\tprint(max(3u64, 2u64))\n"
        "\tprint(abs(-5i32))\n"
        "\tprint(sqrt(4f32))\n"
        "\tMUTABLE VALUE VARIABLE values: ARRAY OF u32 = ARRAY 3u32, 1u32, 2u32 END\n"
        "\tvalues.sort()\n"
        "\tprint(values AT 0)\n"
        "\tprint(values.sum())\n"
        "\tIMMUTABLE VALUE VARIABLE empty: ARRAY OF i32 = ARRAY END\n"
        "\tprint(empty.sum())\n"
        "END FUNCTION main\n",
        "42\ntrue\n18446744073709551615\ntrue\n1.5\n2\n3\n5\n2\n1\n"
        "6\n0\n");
}

static void test_patterns_and_generics(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION classify(IMMUTABLE VALUE value: i32) RETURNS IMMUTABLE VALUE string:\n"
        "\tMATCH value:\n"
        "\t\tCASE 0i32:\n"
        "\t\t\tRETURN \"zero\"\n"
        "\t\tEND\n"
        "\t\tCASE 1i32..=9i32:\n"
        "\t\t\tRETURN \"small\"\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tRETURN \"other\"\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION classify\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(identity OF i32(42i32))\n"
        "\tprint(identity OF u64(7u64))\n"
        "\tprint(classify(5i32))\n"
        "\tprint(classify(-3i32))\n"
        "\tIMMUTABLE VALUE VARIABLE x: u64 = 9u64\n"
        "\tMATCH x:\n"
        "\t\tCASE 9u64:\n"
        "\t\t\tprint(\"nine\")\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(\"other\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "42\n7\nsmall\nother\nnine\n");
}

static void test_interpolation_and_increment(void) {
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE n: u32 = 41u32\n"
        "\tBIND n + 1u32 TO n\n"
        "\tprint(\"n={n} f={1.5f32} big={18446744073709551615u64}\")\n"
        "END FUNCTION main\n",
        "n=42 f=1.5 big=18446744073709551615\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_sized_literals_and_arithmetic);
    RUN_TEST(test_no_implicit_conversion);
    RUN_TEST(test_checked_overflow_per_type);
    RUN_TEST(test_wrapping_and_conversions);
    RUN_TEST(test_parse_and_core);
    RUN_TEST(test_patterns_and_generics);
    RUN_TEST(test_interpolation_and_increment);
    return UNITY_END();
}
