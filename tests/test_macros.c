#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_expression_macro(void) {
    expect_output(
        "macro_rules! twice:\n"
        "\t($e:expr) => { $e + $e }\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(twice!(21))\n"
        "\tprint(twice![1 + 2])\n"
        "end\n",
        "42\n6\n");
}

static void test_repetition_and_recursion(void) {
    expect_output(
        "macro_rules! sum:\n"
        "\t() => { 0 }\n"
        "\t($first:expr $(, $rest:expr)*) => { $first + "
        "sum!($($rest),*) }\n"
        "end\n"
        "macro_rules! count:\n"
        "\t($($e:expr),*) => { len([$($e),*]) }\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(sum!(1, 2, 3, 4))\n"
        "\tprint(sum!())\n"
        "\tprint(count!(9, 8, 7))\n"
        "end\n",
        "10\n0\n3\n");
}

static void test_nested_repetition(void) {
    /* Regression: repetition pattern depth must not conflate
       with iteration recursion depth. */
    expect_output(
        "macro_rules! grid:\n"
        "\t($([$($e:expr),*]),*) => { [$([$($e),*]),*] }\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet rows: int[][] = grid!([1, 2], [3, 4, 5])\n"
        "\tprint(rows[0][1] + rows[1][2])\n"
        "end\n",
        "7\n");
}

static void test_hygiene(void) {
    /* The transcriber's temp must not capture the call site's
       temp, and the argument still sees the call site's. */
    expect_output(
        "macro_rules! with_temp:\n"
        "\t($e:expr) => { (fn() -> int:\n"
        "\t\tlet temp: int = $e\n"
        "\t\treturn temp * 2\n"
        "\tend)() }\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet temp: int = 100\n"
        "\tprint(with_temp!(temp + 1))\n"
        "\tprint(temp)\n"
        "end\n",
        "202\n100\n");
}

static void test_statement_macro_and_fragments(void) {
    expect_output(
        "macro_rules! greet:\n"
        "\t($name:ident) => {\n"
        "\t\tprint(\"hello\")\n"
        "\t\tprint($name)\n"
        "\t}\n"
        "end\n"
        "macro_rules! typed:\n"
        "\t($t:ty, $v:literal) => { (fn(x: $t) -> $t:\n"
        "\t\treturn x\n"
        "\tend)($v) }\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet who: string = \"freya\"\n"
        "\tgreet!(who)\n"
        "\tprint(typed!(int, 7))\n"
        "end\n",
        "hello\nfreya\n7\n");
}

static void test_expansion_errors(void) {
    expect_error(
        "function main() -> void:\n"
        "\tprint(nope!(1))\n"
        "end\n",
        "unknown macro");
    expect_error(
        "macro_rules! one:\n"
        "\t($e:expr) => { $e }\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(one!(1, 2))\n"
        "end\n",
        "no rule");
    expect_error(
        "macro_rules! loop_forever:\n"
        "\t() => { loop_forever!() }\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(loop_forever!())\n"
        "end\n",
        "too deeply");
    expect_error(
        "macro_rules! bad:\n"
        "\t($e:expr) => { $missing }\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(bad!(1))\n"
        "end\n",
        "missing");
}

static void test_tt_fragment(void) {
    expect_output(
        "macro_rules! list:\n"
        "\t($($e:tt),*) => { [$($e),*] }\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(list!(10, 20, 30)[2])\n"
        "end\n",
        "30\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_expression_macro);
    RUN_TEST(test_repetition_and_recursion);
    RUN_TEST(test_nested_repetition);
    RUN_TEST(test_hygiene);
    RUN_TEST(test_statement_macro_and_fragments);
    RUN_TEST(test_expansion_errors);
    RUN_TEST(test_tt_fragment);
    return UNITY_END();
}
