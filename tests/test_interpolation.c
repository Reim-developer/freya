#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_scalars_and_expressions(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable name: string = \"freya\"\n"
        "\tvariable n: integer = 42\n"
        "\tprint(\"hello, {name}! n={n + 1} pi={3.5} ok={true}\")\n"
        "\tprint(\"{name} {name}\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("hello, freya! n=43 pi=3.5 ok=true\n"
                             "freya freya\n",
                             result.output);
}

static void test_literal_braces(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tprint(\"{{literal}} and } brace\")\n"
        "\tprint(\"no interpolation here\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("{literal}} and } brace\n"
                             "no interpolation here\n",
                             result.output);
}

static void test_nested_and_braced_expressions(void) {
    RunResult result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable n: integer = 42\n"
        "\tprint(\"nested {\"inner {n}\"} done\")\n"
        "\tprint(\"x={new Point(x: 7).x}\")\n"
        "\tprint(\"{len(\"abc\")}\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("nested inner 42 done\nx=7\n3\n",
                             result.output);
}

static void test_evaluation_order(void) {
    RunResult result = run_source(
        "private function trace(value: integer) returns integer:\n"
        "\tprint(value)\n"
        "\treturn value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(\"{trace(1)}-{trace(2)}\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n2\n1-2\n", result.output);
}

static void test_invalid_expression(void) {
    RunResult empty = run_source(
        "private function main() returns void:\n"
        "\tprint(\"{}\")\n"
        "end\n");
    RunResult spec = run_source(
        "private function main() returns void:\n"
        "\tprint(\"{1:.2}\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, empty.status);
    TEST_ASSERT_EQUAL_INT(1, spec.status);
    TEST_ASSERT_NOT_NULL(strstr(spec.diagnostics, "format precision"));
}

static void test_unterminated(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tprint(\"{1\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "unterminated"));
}

static void test_non_scalar_rejected(void) {
    RunResult tuple = run_source(
        "private function main() returns void:\n"
        "\tprint(\"{(1, 2)}\")\n"
        "end\n");
    RunResult array = run_source(
        "private function main() returns void:\n"
        "\tprint(\"{[1, 2]}\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, tuple.status);
    TEST_ASSERT_NOT_NULL(strstr(tuple.diagnostics, "cannot interpolate"));
    TEST_ASSERT_EQUAL_INT(1, array.status);
    TEST_ASSERT_NOT_NULL(strstr(array.diagnostics, "cannot interpolate"));
}

static void test_const_interpolation_rejected(void) {
    RunResult result = run_source(
        "private constant GREETING: string = \"hi {1}\"\n"
        "private function main() returns void:\n"
        "\tprint(GREETING)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "literal"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_scalars_and_expressions);
    RUN_TEST(test_literal_braces);
    RUN_TEST(test_nested_and_braced_expressions);
    RUN_TEST(test_evaluation_order);
    RUN_TEST(test_invalid_expression);
    RUN_TEST(test_unterminated);
    RUN_TEST(test_non_scalar_rejected);
    RUN_TEST(test_const_interpolation_rejected);
    return UNITY_END();
}
