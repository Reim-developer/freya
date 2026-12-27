#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_result_propagation(void) {
    RunResult result = run_source(
        "private function parse_positive(text: string) returns Result<integer, string>:\n"
        "\tvariable value: integer = text.parse_integer() otherwise error\n"
        "\tif value <= 0:\n"
        "\t\treturn Failure(\"not positive\")\n"
        "\tend\n"
        "\treturn Success(value)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(parse_positive(\"42\").value_or(-1))\n"
        "\tprint(parse_positive(\"x\").value_or(-1))\n"
        "\tprint(parse_positive(\"-3\").is_failure())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("42\n-1\ntrue\n", result.output);
}

static void test_option_propagation(void) {
    RunResult result = run_source(
        "private function head_plus(mutable variable xs: integer[]) returns Option<integer>:\n"
        "\tvariable head: integer = xs.pop() otherwise absent\n"
        "\treturn Some(head + 1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(head_plus([10, 20]).value_or(-1))\n"
        "\tprint(head_plus([]).value_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("21\n-1\n", result.output);
}

static void test_propagation_mid_expression(void) {
    RunResult result = run_source(
        "private function maybe(flag: boolean) returns Option<string>:\n"
        "\tif flag:\n"
        "\t\treturn Some(\"value\")\n"
        "\tend\n"
        "\treturn None\n"
        "end\n"
        "private function join(flag: boolean) returns Option<string>:\n"
        "\tvariable inner: string = maybe(flag) otherwise absent\n"
        "\treturn Some(\"prefix-\" + inner + \"-suffix\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(join(true).value_or(\"none\"))\n"
        "\tprint(join(false).value_or(\"none\"))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("prefix-value-suffix\nnone\n",
                             result.output);
}

static void test_propagation_in_lambda_and_generic(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n" "private generic function value_or(value: Option<T>, fallback: T) where T: typing::AnyType returns T:\n"
        "\tvariable f: Function(Option<T>) returns Option<T> =\n"
        "\t\tanonymous function (v: Option<T>) returns Option<T>:\n"
        "\t\t\tvariable inner: T = v otherwise absent\n"
        "\t\t\treturn Some(inner)\n"
        "\t\tend\n"
        "\treturn f(value).value_or(fallback)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(value_or<integer>(Some(3), 9))\n"
        "\tprint(value_or<integer>(None, 9))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n9\n", result.output);
}

static void test_propagation_method_writeback(void) {
    RunResult result = run_source(
        "private structure Counter:\n"
        "\tpublic field current: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic function take(mutable variable self: Counter) returns Option<integer>:\n"
        "\t\tself.current += 1\n"
        "\t\tvariable value: Option<integer> = None\n"
        "\t\tvariable ignored: integer = value otherwise absent\n"
        "\t\treturn Some(ignored)\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable counter: Counter = new Counter(current: 41)\n"
        "\tprint(counter.take().value_or(-1))\n"
        "\tprint(counter.current)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("-1\n42\n", result.output);
}

static void test_conditional_still_works(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable flag: boolean = true\n"
        "\tprint(flag ? \"yes\" : \"no\")\n"
        "\tprint(1 < 2 ? 10 : 20)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("yes\n10\n", result.output);
}

static void test_otherwise_wrong_return_type(void) {
    RunResult result = run_source(
        "private function f(value: Option<integer>) returns integer:\n"
        "\treturn value otherwise absent\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(Some(1)))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "requires the "
                                                   "enclosing function"));
}

static void test_otherwise_error_type_mismatch(void) {
    RunResult result = run_source(
        "private function f(value: Result<integer, string>) returns Result<integer, integer>:\n"
        "\tvariable n: integer = value otherwise error\n"
        "\treturn Success(n)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(Success(1)).value_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error type mismatch"));
}

static void test_otherwise_non_option_operand(void) {
    RunResult result = run_source(
        "private function f() returns Option<integer>:\n"
        "\tvariable n: integer = 42 otherwise absent\n"
        "\treturn Some(n)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f().value_or(-1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "requires an Option<T> operand"));
}

static void test_otherwise_option_in_result_function(void) {
    RunResult result = run_source(
        "private function f(value: Option<integer>) returns Result<integer, string>:\n"
        "\tvariable n: integer = value otherwise absent\n"
        "\treturn Success(n)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(Some(1)).value_or(-1))\n"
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
    RUN_TEST(test_otherwise_wrong_return_type);
    RUN_TEST(test_otherwise_error_type_mismatch);
    RUN_TEST(test_otherwise_non_option_operand);
    RUN_TEST(test_otherwise_option_in_result_function);
    return UNITY_END();
}
