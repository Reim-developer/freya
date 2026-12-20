#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_greet_shape(void) {
    RunResult result = run_source(
        "function greet(name: string) -> void:\n"
        "\tprint(name)\n"
        "end\n"
        "function main() -> void:\n"
        "\tgreet(\"freya\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("freya\n", result.output);
}

static void test_precedence(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(1 + 2 * 3)\n"
        "\tprint((1 + 2) * 3)\n"
        "\tprint(10 - 4 - 3)\n"
        "\tprint(not true and false)\n"
        "end\n");
    TEST_ASSERT_EQUAL_STRING("7\n9\n3\nfalse\n", result.output);
}

static void test_continuation_after_operator(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tlet x: int = 1 +\n"
        "\t\t2\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n", result.output);
}

static void test_missing_end(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(1)\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "'end'"));
}

static void test_missing_newline_between_statements(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(1) print(2)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_top_level_statement_rejected(void) {
    RunResult result = run_source("print(1)\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "import, use, function, struct, class, enum, trait, type, const, test, setup, teardown, macro, template, or impl"));
}

static void test_forward_reference(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(later())\n"
        "end\n"
        "function later() -> int:\n"
        "\treturn 42\n"
        "end\n");
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_greet_shape);
    RUN_TEST(test_precedence);
    RUN_TEST(test_continuation_after_operator);
    RUN_TEST(test_missing_end);
    RUN_TEST(test_missing_newline_between_statements);
    RUN_TEST(test_top_level_statement_rejected);
    RUN_TEST(test_forward_reference);
    return UNITY_END();
}
