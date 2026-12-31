#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_bitwise_and_shift(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(6 & 3)\n"
    	"\tprint(6 | 3)\n"
    	"\tprint(6 ^ 3)\n"
    	"\tprint(~5)\n"
    	"\tprint(1 << 10)\n"
    	"\tprint(-16 >> 2)\n"
    	"\tprint(-1 >> 63)\n"
    	"\tprint(1 << 63)\n"
    	"\tprint(6 & 3 EQUAL 2)\n"
    	"\tprint(1 + 2 << 3)\n"
    	"\tprint(1 << 2 + 1)\n"
    	"END FUNCTION main\n",
                  "2\n7\n5\n-6\n1024\n-4\n-1\n"
                  "-9223372036854775808\ntrue\n24\n8\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 << 64)\n"
    	"END FUNCTION main\n",
                 "shift count out of range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 >> -1)\n"
    	"END FUNCTION main\n",
                 "shift count out of range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1.5 & 2)\n"
    	"END FUNCTION main\n",
                 "bitwise operators require two integer operands of the same type");
}

static void test_exponent_and_floor_division(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(2 ** 10)\n"
    	"\tprint(-2 ** 2)\n"
    	"\tprint((-2) ** 2)\n"
    	"\tprint(2 ** 3 ** 2)\n"
    	"\tprint(0 ** 0)\n"
    	"\tprint(2.0 ** -2.0)\n"
    	"\tprint(9.0 ** 0.5)\n"
    	"\tprint(-7 DIV 2)\n"
    	"\tprint(7 DIV -2)\n"
    	"\tprint(-7.0 DIV 2.0)\n"
    	"END FUNCTION main\n",
                  "1024\n-4\n4\n512\n1\n0.25\n3\n-4\n-4\n-4\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(2 ** -1)\n"
    	"END FUNCTION main\n",
                 "negative exponent");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(10 ** 30)\n"
    	"END FUNCTION main\n",
                 "integer overflow");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1 DIV 0)\n"
    	"END FUNCTION main\n",
                 "division by zero");
}

static void test_string_repeat_and_index(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"ab\" * 3)\n"
    	"\tprint(2 * \"xy\")\n"
    	"\tprint(\"ab\" * 0)\n"
    	"\tprint(\"hello\" AT 1)\n"
    	"END FUNCTION main\n",
                  "ababab\nxyxy\n\ne\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"ab\" * -1)\n"
    	"END FUNCTION main\n",
                 "repeat count is negative");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"hi\" AT 2)\n"
    	"END FUNCTION main\n",
                 "string index 2 is out of bounds");
}

static void test_compound_assignment(void) {
    expect_output(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION next(MUTABLE VALUE state: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND state AT 0 + 1 TO state AT 0\n"
        "\tRETURN state AT 0 - 1\n"
        "END FUNCTION next\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE x: integer = 10\n"
        "\tBIND x + 5 TO x\n"
        "\tBIND x - 3 TO x\n"
        "\tBIND x * 2 TO x\n"
        "\tBIND x / 4 TO x\n"
        "\tBIND x % 4 TO x\n"
        "\tBIND x | 8 TO x\n"
        "\tBIND x & 12 TO x\n"
        "\tBIND x ^ 3 TO x\n"
        "\tBIND x << 2 TO x\n"
        "\tBIND x >> 1 TO x\n"
        "\tBIND x ** 2 TO x\n"
        "\tBIND x DIV 7 TO x\n"
        "\tprint(x)\n"
        "\tMUTABLE VALUE VARIABLE point: Point = NEW Point(x: 1)\n"
        "\tBIND point.x + 41 TO point.x\n"
        "\tprint(point.x)\n"
        "\tMUTABLE VALUE VARIABLE state: SHARED ARRAY OF integer = ARRAY 0 END AS SHARED ARRAY OF integer\n"
        "\tMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 10, 20 END\n"
        "\tIMMUTABLE VALUE VARIABLE index: integer = next(state)\n"
        "\tBIND xs AT index + (next(state) * 100) TO xs AT index\n"
        "\tprint(xs AT 0)\n"
        "\tprint(xs AT 1)\n"
        "\tprint(state AT 0)\n"
        "\tMUTABLE VALUE VARIABLE s: string = \"ab\"\n"
        "\tBIND s * 2 TO s\n"
        "\tBIND s + \"c\" TO s\n"
        "\tprint(s)\n"
        "\tMUTABLE VALUE VARIABLE f: float = 1.5\n"
        "\tBIND f + 1.0 TO f\n"
        "\tBIND f - 1.0 TO f\n"
        "\tprint(f)\n"
        "\tBIND x + 1 TO x\n"
        "\tBIND x + 1 TO x\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        "69\n42\n110\n20\n2\nababc\n1.5\n71\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
    	"\tBIND x + 1 TO x\n"
    	"END FUNCTION main\n",
                 "immutable");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE x: integer = 1\n"
    	"\tprint(x++)\n"
    	"END FUNCTION main\n",
                 "expected");
}

static void test_conditional_short_circuit(void) {
    expect_output(
        "PRIVATE FUNCTION bump(MUTABLE VALUE state: SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND state AT 0 + 1 TO state AT 0\n"
        "\tRETURN state AT 0\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE state: SHARED ARRAY OF integer = ARRAY 0 END AS SHARED ARRAY OF integer\n"
        "\tprint(CHOOSE bump(state) WHEN TRUE OTHERWISE bump(state))\n"
        "\tprint(CHOOSE bump(state) WHEN FALSE OTHERWISE bump(state))\n"
        "\tprint(state AT 0)\n"
        "\tprint(CHOOSE (CHOOSE \"a\" WHEN 3 LESS THAN 4 OTHERWISE \"b\") WHEN 1 LESS THAN 2 OTHERWISE \"c\")\n"
        "END FUNCTION main\n",
        "1\n2\n2\na\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(CHOOSE 1 WHEN TRUE OTHERWISE \"x\")\n"
    	"END FUNCTION main\n",
                 "conditional branch type mismatch");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(CHOOSE 2 WHEN 1 OTHERWISE 3)\n"
    	"END FUNCTION main\n",
                 "conditional condition must be boolean");
}

static void test_membership(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3 END\n"
    	"\tprint(2 IN xs)\n"
    	"\tprint(9 IN xs)\n"
    	"\tprint(9 NOT IN xs)\n"
    	"\tprint(\"ell\" IN \"hello\")\n"
    	"\tprint(EMPTY STRING IN \"hello\")\n"
    	"\tprint(\"z\" NOT IN \"hello\")\n"
    	"\tprint(3 IN 1..4)\n"
    	"\tprint(4 IN 1..4)\n"
    	"\tprint(4 IN 1..=4)\n"
    	"\tIMMUTABLE VALUE VARIABLE names: ARRAY OF string = ARRAY \"a\", \"b\" END\n"
    	"\tprint(\"b\" IN names)\n"
    	"END FUNCTION main\n",
                  "true\nfalse\ntrue\ntrue\ntrue\ntrue\n"
                  "true\nfalse\ntrue\ntrue\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"x\" IN ARRAY 1, 2 END)\n"
    	"END FUNCTION main\n",
                 "membership in an array");
}

static void test_slicing(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2, 3, 4 END\n"
    	"\tIMMUTABLE VALUE VARIABLE mid: ARRAY OF integer = xs AT 1..3\n"
    	"\tprint(len(mid))\n"
    	"\tprint(mid AT 0)\n"
    	"\tprint(mid AT 1)\n"
    	"\tprint(xs AT ..2 AT 1)\n"
    	"\tprint(xs AT 2.. AT 0)\n"
    	"\tprint(len(xs AT ..))\n"
    	"\tprint(\"hello\" AT 1..4)\n"
    	"\tprint(\"hello\" AT ..2)\n"
    	"\tprint(\"hello\" AT 3..)\n"
    	"\tMUTABLE VALUE VARIABLE ys: ARRAY OF integer = xs AT 0..2\n"
    	"\tBIND 99 TO ys AT 0\n"
    	"\tprint(xs AT 0)\n"
    	"END FUNCTION main\n",
                  "2\n2\n3\n2\n3\n4\nell\nhe\nlo\n1\n");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1, 2 END\n"
    	"\tprint(xs AT 0..3 AT 0)\n"
    	"END FUNCTION main\n",
                 "slice bounds 0..3 are out of range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"hi\" AT 2..1)\n"
    	"END FUNCTION main\n",
                 "slice bounds 2..1 are out of range");
    expect_error("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(\"hi\" AT (-1)..1)\n"
    	"END FUNCTION main\n",
                 "slice bounds -1..1 are out of range");
}

static void test_range_values(void) {
    expect_output("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE r: range = 2..5\n"
    	"\tprint(len(r))\n"
    	"\tprint(len(2..=5))\n"
    	"\tprint(len(5..2))\n"
    	"\tprint(r EQUAL 2..5)\n"
    	"\tprint(r NOT EQUAL 2..=5)\n"
    	"\tMUTABLE VALUE VARIABLE total: integer = 0\n"
    	"\tFOR IMMUTABLE VALUE i: integer IN r:\n"
    	"\t\tBIND total + i TO total\n"
    	"\tEND\n"
    	"\tprint(total)\n"
    	"END FUNCTION main\n",
                  "3\n4\n0\ntrue\ntrue\n9\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_bitwise_and_shift);
    RUN_TEST(test_exponent_and_floor_division);
    RUN_TEST(test_string_repeat_and_index);
    RUN_TEST(test_compound_assignment);
    RUN_TEST(test_conditional_short_circuit);
    RUN_TEST(test_membership);
    RUN_TEST(test_slicing);
    RUN_TEST(test_range_values);
    return UNITY_END();
}
