#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_sized_literals_and_arithmetic(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar a: i32 = 40i32\n"
        "\tvar b: u32 = 4294967295u32\n"
        "\tvar c: u64 = 18446744073709551615u64\n"
        "\tvar d: f32 = 1.5f32\n"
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
        "\tprint(5i32 < 6i32)\n"
        "\tprint(c == 18446744073709551615u64)\n"
        "end\n",
        "42\n4294967294\n6148914691236517205\n3\n-2147483648\n"
        "0.300000012\n1\n9223372036854775808\n2147483648\n-2\n"
        "1073741824\n4294967295\ntrue\ntrue\n");
}

static void test_no_implicit_conversion(void) {
    expect_error("private function main() -> void:\n"
                 "\tvar a: i32 = 1\nend\n",
                 "expected i32, found int");
    expect_error("private function main() -> void:\n"
                 "\tprint(1i32 + 1)\nend\n",
                 "same type");
    expect_error("private function main() -> void:\n"
                 "\tprint(1f32 + 1.0)\nend\n",
                 "same type");
    expect_error("private function main() -> void:\n"
                 "\tprint(-1u32)\nend\n",
                 "unsigned values have no negation");
    expect_error("private function main() -> void:\n"
                 "\tprint(1i64)\nend\n",
                 "invalid numeric literal suffix");
    expect_error("private function main() -> void:\n"
                 "\tprint(2147483648i32)\nend\n",
                 "integer literal is too large for its type");
    expect_error("private function main() -> void:\n"
                 "\tprint(18446744073709551616u64)\nend\n",
                 "integer literal is too large for its type");
}

static void test_checked_overflow_per_type(void) {
    expect_error("private function main() -> void:\n"
                 "\tprint(2147483647i32 + 1i32)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tprint(4294967295u32 + 1u32)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tprint(18446744073709551615u64 + 1u64)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tprint(0u32 - 1u32)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tprint(65536u32 * 65536u32)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tvar a: i32 = -2147483648i32\n"
                 "\tprint(a / -1i32)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tvar a: i32 = -2147483648i32\n"
                 "\tprint(-a)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tprint(2i32 ** 31i32)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n"
                 "\tprint(1i32 << 32)\nend\n",
                 "shift count out of range");
    expect_error("private function main() -> void:\n"
                 "\tprint(1u64 / 0u64)\nend\n",
                 "division by zero");
    expect_error("private function main() -> void:\n"
                 "\tprint(abs(-2147483648i32))\nend\n",
                 "integer overflow");
}

static void test_wrapping_and_conversions(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tprint(2147483647i32.wrapping_add(1i32))\n"
        "\tprint(0u64.wrapping_sub(1u64))\n"
        "\tprint(65536u32.wrapping_mul(65536u32))\n"
        "\tprint(i32(42))\n"
        "\tprint(u64(42i32))\n"
        "\tprint(int(42u32))\n"
        "\tprint(f32(0.5))\n"
        "\tprint(float(1.5f32))\n"
        "\tprint(int(-2.9))\n"
        "\tprint(u32(-0.5))\n"
        "end\n",
        "-2147483648\n18446744073709551615\n0\n42\n42\n42\n0.5\n"
        "1.5\n-2\n0\n");
    expect_error("private function main() -> void:\n"
                 "\tprint(i32(3000000000))\nend\n",
                 "out of i32 range");
    expect_error("private function main() -> void:\n"
                 "\tprint(u32(-1))\nend\n",
                 "out of u32 range");
    expect_error("private function main() -> void:\n"
                 "\tprint(int(18446744073709551615u64))\nend\n",
                 "out of int range");
    expect_error("private function main() -> void:\n"
                 "\tprint(i32(1.0 / 0.0))\nend\n",
                 "division by zero");
}

static void test_parse_and_core(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tprint(\"42\".parse_i32().unwrap_or(0i32))\n"
        "\tprint(\"-1\".parse_u32().is_err())\n"
        "\tprint(\"18446744073709551615\".parse_u64().unwrap_or(0u64))\n"
        "\tprint(\"18446744073709551616\".parse_u64().is_err())\n"
        "\tprint(\"1.5\".parse_f32().unwrap_or(0f32))\n"
        "\tprint(min(3i32, 2i32))\n"
        "\tprint(max(3u64, 2u64))\n"
        "\tprint(abs(-5i32))\n"
        "\tprint(sqrt(4f32))\n"
        "\tmutable var values: u32[] = [3u32, 1u32, 2u32]\n"
        "\tvalues.sort()\n"
        "\tprint(values[0])\n"
        "\tprint(values.sum())\n"
        "\tvar empty: i32[] = []\n"
        "\tprint(empty.sum())\n"
        "end\n",
        "42\ntrue\n18446744073709551615\ntrue\n1.5\n2\n3\n5\n2\n1\n"
        "6\n0\n");
}

static void test_patterns_and_generics(void) {
    expect_output(
        "private function identity<T>(value: T) -> T:\n"
        "\treturn value\n"
        "end\n"
        "private function classify(value: i32) -> string:\n"
        "\tmatch value:\n"
        "\t\t0i32:\n"
        "\t\t\treturn \"zero\"\n"
        "\t\tend\n"
        "\t\t1i32..=9i32:\n"
        "\t\t\treturn \"small\"\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\treturn \"other\"\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(identity<i32>(42i32))\n"
        "\tprint(identity<u64>(7u64))\n"
        "\tprint(classify(5i32))\n"
        "\tprint(classify(-3i32))\n"
        "\tvar x: u64 = 9u64\n"
        "\tmatch x:\n"
        "\t\t9u64:\n"
        "\t\t\tprint(\"nine\")\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\tprint(\"other\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "42\n7\nsmall\nother\nnine\n");
}

static void test_interpolation_and_increment(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tmutable var n: u32 = 41u32\n"
        "\tn++\n"
        "\tprint(\"n={n} f={1.5f32} big={18446744073709551615u64}\")\n"
        "end\n",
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
