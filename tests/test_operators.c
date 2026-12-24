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

static void test_bitwise_and_shift(void) {
    expect_output("private function main() -> void:\n"
                  "\tprint(6 & 3)\n"
                  "\tprint(6 | 3)\n"
                  "\tprint(6 ^ 3)\n"
                  "\tprint(~5)\n"
                  "\tprint(1 << 10)\n"
                  "\tprint(-16 >> 2)\n"
                  "\tprint(-1 >> 63)\n"
                  "\tprint(1 << 63)\n"
                  "\tprint(6 & 3 == 2)\n"
                  "\tprint(1 + 2 << 3)\n"
                  "\tprint(1 << 2 + 1)\n"
                  "end\n",
                  "2\n7\n5\n-6\n1024\n-4\n-1\n"
                  "-9223372036854775808\ntrue\n24\n8\n");
    expect_error("private function main() -> void:\n\tprint(1 << 64)\nend\n",
                 "shift count out of range");
    expect_error("private function main() -> void:\n\tprint(1 >> -1)\nend\n",
                 "shift count out of range");
    expect_error("private function main() -> void:\n\tprint(1.5 & 2)\nend\n",
                 "bitwise operators require two integer operands of the same type");
}

static void test_exponent_and_floor_division(void) {
    expect_output("private function main() -> void:\n"
                  "\tprint(2 ** 10)\n"
                  "\tprint(-2 ** 2)\n"
                  "\tprint((-2) ** 2)\n"
                  "\tprint(2 ** 3 ** 2)\n"
                  "\tprint(0 ** 0)\n"
                  "\tprint(2.0 ** -2.0)\n"
                  "\tprint(9.0 ** 0.5)\n"
                  "\tprint(-7 div 2)\n"
                  "\tprint(7 div -2)\n"
                  "\tprint(-7.0 div 2.0)\n"
                  "end\n",
                  "1024\n-4\n4\n512\n1\n0.25\n3\n-4\n-4\n-4\n");
    expect_error("private function main() -> void:\n\tprint(2 ** -1)\nend\n",
                 "negative exponent");
    expect_error("private function main() -> void:\n\tprint(10 ** 30)\nend\n",
                 "integer overflow");
    expect_error("private function main() -> void:\n\tprint(1 div 0)\nend\n",
                 "division by zero");
}

static void test_string_repeat_and_index(void) {
    expect_output("private function main() -> void:\n"
                  "\tprint(\"ab\" * 3)\n"
                  "\tprint(2 * \"xy\")\n"
                  "\tprint(\"ab\" * 0)\n"
                  "\tprint(\"hello\"[1])\n"
                  "end\n",
                  "ababab\nxyxy\n\ne\n");
    expect_error("private function main() -> void:\n\tprint(\"ab\" * -1)\nend\n",
                 "repeat count is negative");
    expect_error("private function main() -> void:\n\tprint(\"hi\"[2])\nend\n",
                 "string index 2 is out of bounds");
}

static void test_compound_assignment(void) {
    expect_output(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "end\n"
        "private function next(mutable var state: int[]) -> int:\n"
        "\tstate[0] = state[0] + 1\n"
        "\treturn state[0] - 1\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var x: int = 10\n"
        "\tx += 5\n"
        "\tx -= 3\n"
        "\tx *= 2\n"
        "\tx /= 4\n"
        "\tx %= 4\n"
        "\tx |= 8\n"
        "\tx &= 12\n"
        "\tx ^= 3\n"
        "\tx <<= 2\n"
        "\tx >>= 1\n"
        "\tx **= 2\n"
        "\tx = x div 7\n"
        "\tprint(x)\n"
        "\tmutable var point: Point = Point { x: 1 }\n"
        "\tpoint.x += 41\n"
        "\tprint(point.x)\n"
        "\tmutable var state: int[] = [0]\n"
        "\tmutable var xs: int[] = [10, 20]\n"
        "\txs[next(state)] += next(state) * 100\n"
        "\tprint(xs[0])\n"
        "\tprint(xs[1])\n"
        "\tprint(state[0])\n"
        "\tmutable var s: string = \"ab\"\n"
        "\ts *= 2\n"
        "\ts += \"c\"\n"
        "\tprint(s)\n"
        "\tmutable var f: float = 1.5\n"
        "\tf++\n"
        "\t--f\n"
        "\tprint(f)\n"
        "\tx++\n"
        "\t++x\n"
        "\tprint(x)\n"
        "end\n",
        "69\n42\n110\n20\n2\nababc\n1.5\n71\n");
    expect_error("private function main() -> void:\n"
                 "\tvar x: int = 1\n"
                 "\tx += 1\n"
                 "end\n",
                 "immutable");
    expect_error("private function main() -> void:\n"
                 "\tmutable var x: int = 1\n"
                 "\tprint(x++)\n"
                 "end\n",
                 "expected");
}

static void test_ternary_short_circuit(void) {
    expect_output(
        "private function bump(mutable var state: int[]) -> int:\n"
        "\tstate[0] = state[0] + 1\n"
        "\treturn state[0]\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable var state: int[] = [0]\n"
        "\tprint(true ? bump(state) : bump(state))\n"
        "\tprint(false ? bump(state) : bump(state))\n"
        "\tprint(state[0])\n"
        "\tprint(1 < 2 ? 3 < 4 ? \"a\" : \"b\" : \"c\")\n"
        "end\n",
        "1\n2\n2\na\n");
    expect_error("private function main() -> void:\n"
                 "\tprint(true ? 1 : \"x\")\n"
                 "end\n",
                 "conditional branch type mismatch");
    expect_error("private function main() -> void:\n"
                 "\tprint(1 ? 2 : 3)\n"
                 "end\n",
                 "conditional condition must be bool");
}

static void test_membership(void) {
    expect_output("private function main() -> void:\n"
                  "\tvar xs: int[] = [1, 2, 3]\n"
                  "\tprint(2 in xs)\n"
                  "\tprint(9 in xs)\n"
                  "\tprint(9 not in xs)\n"
                  "\tprint(\"ell\" in \"hello\")\n"
                  "\tprint(\"\" in \"hello\")\n"
                  "\tprint(\"z\" not in \"hello\")\n"
                  "\tprint(3 in 1..4)\n"
                  "\tprint(4 in 1..4)\n"
                  "\tprint(4 in 1..=4)\n"
                  "\tvar names: string[] = [\"a\", \"b\"]\n"
                  "\tprint(\"b\" in names)\n"
                  "end\n",
                  "true\nfalse\ntrue\ntrue\ntrue\ntrue\n"
                  "true\nfalse\ntrue\ntrue\n");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"x\" in [1, 2])\n"
                 "end\n",
                 "membership in an array");
}

static void test_slicing(void) {
    expect_output("private function main() -> void:\n"
                  "\tvar xs: int[] = [1, 2, 3, 4]\n"
                  "\tvar mid: int[] = xs[1..3]\n"
                  "\tprint(len(mid))\n"
                  "\tprint(mid[0])\n"
                  "\tprint(mid[1])\n"
                  "\tprint(xs[..2][1])\n"
                  "\tprint(xs[2..][0])\n"
                  "\tprint(len(xs[..]))\n"
                  "\tprint(\"hello\"[1..4])\n"
                  "\tprint(\"hello\"[..2])\n"
                  "\tprint(\"hello\"[3..])\n"
                  "\tmutable var ys: int[] = xs[0..2]\n"
                  "\tys[0] = 99\n"
                  "\tprint(xs[0])\n"
                  "end\n",
                  "2\n2\n3\n2\n3\n4\nell\nhe\nlo\n1\n");
    expect_error("private function main() -> void:\n"
                 "\tvar xs: int[] = [1, 2]\n"
                 "\tprint(xs[0..3][0])\n"
                 "end\n",
                 "slice bounds 0..3 are out of range");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"hi\"[2..1])\n"
                 "end\n",
                 "slice bounds 2..1 are out of range");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"hi\"[-1..1])\n"
                 "end\n",
                 "slice bounds -1..1 are out of range");
}

static void test_range_values(void) {
    expect_output("private function main() -> void:\n"
                  "\tvar r: range = 2..5\n"
                  "\tprint(len(r))\n"
                  "\tprint(len(2..=5))\n"
                  "\tprint(len(5..2))\n"
                  "\tprint(r == 2..5)\n"
                  "\tprint(r != 2..=5)\n"
                  "\tmutable var total: int = 0\n"
                  "\tfor i: int in r:\n"
                  "\t\ttotal += i\n"
                  "\tend\n"
                  "\tprint(total)\n"
                  "end\n",
                  "3\n4\n0\ntrue\ntrue\n9\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_bitwise_and_shift);
    RUN_TEST(test_exponent_and_floor_division);
    RUN_TEST(test_string_repeat_and_index);
    RUN_TEST(test_compound_assignment);
    RUN_TEST(test_ternary_short_circuit);
    RUN_TEST(test_membership);
    RUN_TEST(test_slicing);
    RUN_TEST(test_range_values);
    return UNITY_END();
}
