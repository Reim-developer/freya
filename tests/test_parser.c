#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_greet_shape(void) {
    RunResult result = run_source(
        "private function greet(name: string) -> void:\n"
        "\tprint(name)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tgreet(\"freya\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("freya\n", result.output);
}

static void test_precedence(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tprint(1 + 2 * 3)\n"
        "\tprint((1 + 2) * 3)\n"
        "\tprint(10 - 4 - 3)\n"
        "\tprint(not true and false)\n"
        "end\n");
    TEST_ASSERT_EQUAL_STRING("7\n9\n3\nfalse\n", result.output);
}

static void test_continuation_after_operator(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tvar x: int = 1 +\n"
        "\t\t2\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n", result.output);
}

static void test_missing_end(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tprint(1)\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "'end'"));
}

static void test_missing_newline_between_statements(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tprint(1) print(2)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_top_level_statement_rejected(void) {
    RunResult result = run_source("print(1)\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "import, uses, use, function, host function, struct, class, enum, trait, type, const, test, setup, teardown, macro, template, or impl"));
}

static void test_forward_reference(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tprint(later())\n"
        "end\n"
        "private function later() -> int:\n"
        "\treturn 42\n"
        "end\n");
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}

static void test_concise_mode_surface(void) {
    RunResult result = run_source(
        "enable: concise;\n"
        "\n"
        "fib 0 = 0\n"
        "fib 1 = 1\n"
        "fib n = fib (n - 1) + fib (n - 2)\n"
        "\n"
        "classify x\n"
        "    | x < 0 = \"negative\"\n"
        "    | true = \"other\"\n"
        "\n"
        "solve = map (+1) >> filter (>0) >> sum\n"
        "\n"
        "main = do\n"
        "    print $ fib 15\n"
        "    print $ classify (-3)\n"
        "    print $ solve [1, -2, 3]\n"
        "    print $ sum [x * x | x <- [1..5], even x]\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("610\nnegative\n6\n20\n", result.output);
}

static void test_concise_header_must_be_first(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tprint(1)\n"
        "end\n"
        "enable: concise;\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "must be the first declaration"));
}

static void test_concise_unknown_mode(void) {
    RunResult result = run_source(
        "enable: functional;\n"
        "main = print 1\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "unknown mode"));
}

static void test_equation_without_header_rejected(void) {
    RunResult result = run_source("main = print 1\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
}

static void test_concise_ambiguous_inference_diagnostic(void) {
    RunResult result = run_source(
        "enable: concise;\n"
        "\n"
        "f x = x\n"
        "main = print $ f 1\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "cannot infer the type"));
}

static void test_concise_currying_and_class(void) {
    RunResult result = run_source(
        "enable: concise;\n"
        "\n"
        "add x y = x + y\n"
        "inc = add 1\n"
        "\n"
        "Point = class x: int | y: int:\n"
        "    norm2 = x * x + y * y\n"
        "end\n"
        "\n"
        "main = do\n"
        "    var p = Point 3 4\n"
        "    print $ inc 41\n"
        "    print p.norm2\n"
        "    print $ fold (+) 0 [1, 2, 3]\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("42\n25\n6\n", result.output);
}


static void test_compound_assignment_operators(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tmutable var x: int = 10\n"
        "\tx += 5\n"
        "\tprint(x)\n"
        "\tx -= 3\n"
        "\tprint(x)\n"
        "\tx *= 2\n"
        "\tprint(x)\n"
        "\tx /= 4\n"
        "\tprint(x)\n"
        "\tx %= 4\n"
        "\tprint(x)\n"
        "\tx |= 8\n"
        "\tprint(x)\n"
        "\tx &= 12\n"
        "\tprint(x)\n"
        "\tx ^= 3\n"
        "\tprint(x)\n"
        "\tx <<= 2\n"
        "\tprint(x)\n"
        "\tx >>= 1\n"
        "\tprint(x)\n"
        "\tx **= 2\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING(
        "15\n12\n24\n6\n2\n10\n8\n11\n44\n22\n484\n",
        result.output);
}

static void test_concise_operator_sections(void) {
    RunResult result = run_source(
        "enable: concise;\n"
        "\n"
        "main = do\n"
        "    print $ fold (+) 0 [1, 2, 3]\n"
        "    print $ fold (-) 10 [1, 2]\n"
        "    print $ fold (*) 1 [2, 3, 4]\n"
        "    print $ fold (/) 100 [5, 2]\n"
        "    print $ fold (%) 100 [30, 7]\n"
        "    print $ fold (^) 2 [3]\n"
        "    print $ fold (**) 2 [3]\n"
        "    print $ count $ filter (==3) [3, 4]\n"
        "    print $ count $ filter (!=3) [3, 4]\n"
        "    print $ count $ filter (<3) [2, 3]\n"
        "    print $ count $ filter (<=3) [3, 4]\n"
        "    print $ count $ filter (>3) [3, 4]\n"
        "    print $ count $ filter (>=3) [3, 4]\n"
        "    print $ sum $ map (2*) [3, 4]\n"
        "    print $ sum $ map (+1) [3, 4]\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING(
        "6\n7\n24\n10\n3\n8\n8\n1\n1\n1\n1\n1\n2\n14\n9\n",
        result.output);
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
    RUN_TEST(test_concise_mode_surface);
    RUN_TEST(test_concise_header_must_be_first);
    RUN_TEST(test_concise_unknown_mode);
    RUN_TEST(test_equation_without_header_rejected);
    RUN_TEST(test_concise_ambiguous_inference_diagnostic);
    RUN_TEST(test_concise_currying_and_class);
    RUN_TEST(test_compound_assignment_operators);
    RUN_TEST(test_concise_operator_sections);
    return UNITY_END();
}
