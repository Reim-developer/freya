#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_result_propagation(void) {
    RunResult result = run_source(
        "private function parse_positive(text: string) -> Result<integer, string>:\n"
        "\tvariable value: integer = text.parse_integer()?\n"
        "\tif value <= 0:\n"
        "\t\treturn Err(\"not positive\")\n"
        "\tend\n"
        "\treturn Ok(value)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(parse_positive(\"42\").unwrap_or(-1))\n"
        "\tprint(parse_positive(\"x\").unwrap_or(-1))\n"
        "\tprint(parse_positive(\"-3\").is_err())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("42\n-1\ntrue\n", result.output);
}

static void test_option_propagation(void) {
    RunResult result = run_source(
        "private function head_plus(mutable variable xs: integer[]) -> Option<integer>:\n"
        "\tvariable head: integer = xs.pop()?\n"
        "\treturn Some(head + 1)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(head_plus([10, 20]).unwrap_or(-1))\n"
        "\tprint(head_plus([]).unwrap_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("21\n-1\n", result.output);
}

static void test_propagation_mid_expression(void) {
    RunResult result = run_source(
        "private function maybe(flag: boolean) -> Option<string>:\n"
        "\tif flag:\n"
        "\t\treturn Some(\"value\")\n"
        "\tend\n"
        "\treturn None\n"
        "end\n"
        "private function join(flag: boolean) -> Option<string>:\n"
        "\treturn Some(\"prefix-\" + maybe(flag)? + \"-suffix\")\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(join(true).unwrap_or(\"none\"))\n"
        "\tprint(join(false).unwrap_or(\"none\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("prefix-value-suffix\nnone\n",
                             result.output);
}

static void test_propagation_in_lambda_and_generic(void) {
    RunResult result = run_source(
        "private function unwrap_or<T>(value: Option<T>, fallback: T) -> T:\n"
        "\tvariable f: Function(Option<T>) -> Option<T> =\n"
        "\t\tanonymous function (v: Option<T>) -> Option<T> => Some(v?)\n"
        "\treturn f(value).unwrap_or(fallback)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(unwrap_or<integer>(Some(3), 9))\n"
        "\tprint(unwrap_or<integer>(None, 9))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n9\n", result.output);
}

static void test_propagation_method_writeback(void) {
    RunResult result = run_source(
        "private struct Counter:\n"
        "\tpublic current: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function take(mutable variable self: Counter) -> Option<integer>:\n"
        "\t\tself.current += 1\n"
        "\t\tvariable value: Option<integer> = None\n"
        "\t\tvariable ignored: integer = value?\n"
        "\t\treturn Some(ignored)\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tmutable variable counter: Counter = new Counter(current: 41)\n"
        "\tprint(counter.take().unwrap_or(-1))\n"
        "\tprint(counter.current)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("-1\n42\n", result.output);
}

static void test_conditional_still_works(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tvariable flag: boolean = true\n"
        "\tprint(flag ? \"yes\" : \"no\")\n"
        "\tprint(1 < 2 ? 10 : 20)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("yes\n10\n", result.output);
}

static void test_try_wrong_return_type(void) {
    RunResult result = run_source(
        "private function f(value: Option<integer>) -> integer:\n"
        "\treturn value?\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(Some(1)))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "requires the "
                                                   "enclosing function"));
}

static void test_try_error_type_mismatch(void) {
    RunResult result = run_source(
        "private function f(value: Result<integer, string>) -> Result<integer, integer>:\n"
        "\tvariable n: integer = value?\n"
        "\treturn Ok(n)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(Ok(1)).unwrap_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error type mismatch"));
}

static void test_try_non_option_operand(void) {
    RunResult result = run_source(
        "private function f() -> Option<integer>:\n"
        "\tvariable n: integer = 42?\n"
        "\treturn Some(n)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f().unwrap_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "requires an Option or Result"));
}

static void test_try_option_in_result_function(void) {
    RunResult result = run_source(
        "private function f(value: Option<integer>) -> Result<integer, string>:\n"
        "\tvariable n: integer = value?\n"
        "\treturn Ok(n)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(f(Some(1)).unwrap_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "Option<T>"));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_result_propagation);
    RUN_TEST(test_option_propagation);
    RUN_TEST(test_propagation_mid_expression);
    RUN_TEST(test_propagation_in_lambda_and_generic);
    RUN_TEST(test_propagation_method_writeback);
    RUN_TEST(test_conditional_still_works);
    RUN_TEST(test_try_wrong_return_type);
    RUN_TEST(test_try_error_type_mismatch);
    RUN_TEST(test_try_non_option_operand);
    RUN_TEST(test_try_option_in_result_function);
    return UNITY_END();
}
