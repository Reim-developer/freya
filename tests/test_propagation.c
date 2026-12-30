#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void test_result_propagation(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION parse_positive(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE Result OF integer AND string:\n"
        "\tIMMUTABLE VALUE VARIABLE value: integer = text.parse_integer() OTHERWISE ERROR\n"
        "\tIF value LESS THAN OR EQUAL 0:\n"
        "\t\tRETURN Failure(\"not positive\")\n"
        "\tEND\n"
        "\tRETURN Success(value)\n"
        "END FUNCTION parse_positive\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(parse_positive(\"42\").value_or(-1))\n"
        "\tprint(parse_positive(\"x\").value_or(-1))\n"
        "\tprint(parse_positive(\"-3\").is_failure())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("42\n-1\ntrue\n", result.output);
}

static void test_option_propagation(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION head_plus(MUTABLE VALUE xs: ARRAY OF integer) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE head: integer = xs.pop() OTHERWISE ABSENT\n"
        "\tRETURN Some(head + 1)\n"
        "END FUNCTION head_plus\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(head_plus(ARRAY 10, 20 END).value_or(-1))\n"
        "\tprint(head_plus(ARRAY END).value_or(-1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("21\n-1\n", result.output);
}

static void test_propagation_mid_expression(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION maybe(IMMUTABLE VALUE flag: boolean) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\tIF flag:\n"
        "\t\tRETURN Some(\"value\")\n"
        "\tEND\n"
        "\tRETURN None\n"
        "END FUNCTION maybe\n"
        "PRIVATE FUNCTION join(IMMUTABLE VALUE flag: boolean) RETURNS IMMUTABLE VALUE Maybe OF string:\n"
        "\tIMMUTABLE VALUE VARIABLE inner: string = maybe(flag) OTHERWISE ABSENT\n"
        "\tRETURN Some(\"prefix-\" + inner + \"-suffix\")\n"
        "END FUNCTION join\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(join(TRUE).value_or(\"none\"))\n"
        "\tprint(join(FALSE).value_or(\"none\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("prefix-value-suffix\nnone\n",
                             result.output);
}

static void test_propagation_in_lambda_and_generic(void) {
    RunResult result = run_source(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION value_or(IMMUTABLE VALUE value: Maybe OF T, IMMUTABLE VALUE fallback: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE Maybe OF T) RETURNS IMMUTABLE VALUE Maybe OF T =\n"
        "\t\tANONYMOUS FUNCTION (IMMUTABLE VALUE v: Maybe OF T) RETURNS IMMUTABLE VALUE Maybe OF T:\n"
        "\t\t\tIMMUTABLE VALUE VARIABLE inner: T = v OTHERWISE ABSENT\n"
        "\t\t\tRETURN Some(inner)\n"
        "\t\tEND\n"
        "\tRETURN f(value).value_or(fallback)\n"
        "END FUNCTION value_or\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(value_or OF integer(Some(3), 9))\n"
        "\tprint(value_or OF integer(None, 9))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("3\n9\n", result.output);
}

static void test_propagation_method_writeback(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD current: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC FUNCTION take(MUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\t\tBIND SELF.current + 1 TO SELF.current\n"
        "\t\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = None\n"
        "\t\tIMMUTABLE VALUE VARIABLE ignored: integer = value OTHERWISE ABSENT\n"
        "\t\tRETURN Some(ignored)\n"
        "\tEND FUNCTION take\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(current: 41)\n"
        "\tprint(counter.take().value_or(-1))\n"
        "\tprint(counter.current)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("-1\n42\n", result.output);
}

static void test_conditional_still_works(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE flag: boolean = TRUE\n"
        "\tprint(CHOOSE \"yes\" WHEN flag OTHERWISE \"no\")\n"
        "\tprint(CHOOSE 10 WHEN 1 LESS THAN 2 OTHERWISE 20)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("yes\n10\n", result.output);
}

static void test_otherwise_wrong_return_type(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE value: Maybe OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN value OTHERWISE ABSENT\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(Some(1)))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "requires the "
                                                   "enclosing function"));
}

static void test_otherwise_error_type_mismatch(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE value: Result OF integer AND string) RETURNS IMMUTABLE VALUE Result OF integer AND integer:\n"
        "\tIMMUTABLE VALUE VARIABLE n: integer = value OTHERWISE ERROR\n"
        "\tRETURN Success(n)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(Success(1)).value_or(-1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error type mismatch"));
}

static void test_otherwise_non_option_operand(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE Maybe OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE n: integer = 42 OTHERWISE ABSENT\n"
        "\tRETURN Some(n)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f().value_or(-1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "requires a Maybe OF T operand"));
}

static void test_otherwise_option_in_result_function(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE value: Maybe OF integer) RETURNS IMMUTABLE VALUE Result OF integer AND string:\n"
        "\tIMMUTABLE VALUE VARIABLE n: integer = value OTHERWISE ABSENT\n"
        "\tRETURN Success(n)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f(Some(1)).value_or(-1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "Maybe OF T"));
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
