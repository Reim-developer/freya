#include "unity.h"
#include "test_util.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_type_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_initializer_mismatch_blocks_execution(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(\"before\")\n"
        "\tVARIABLE x: integer = \"nope\"\n"
        "\tprint(x)\n"
        "END\n",
        "expected integer, found string");
}

static void test_no_implicit_numeric_conversion(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1 + 2.5)\n"
        "END\n",
        "no implicit conversion");
}

static void test_immutable_assignment(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE x: integer = 1\n"
        "\tBIND 2 TO x\n"
        "END\n",
        "immutable");
}

static void test_missing_return_path(void) {
    expect_type_error(
        "PRIVATE FUNCTION f(n: integer) RETURNS integer:\n"
        "\tIF n GREATER THAN 0:\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1))\n"
        "END\n",
        "may finish without returning");
}

static void test_void_return_value(void) {
    expect_type_error(
        "PRIVATE FUNCTION f() RETURNS void:\n"
        "\tRETURN 1\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tf()\n"
        "END\n",
        "returns void");
}

static void test_unknown_variable_and_function(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(nope)\n"
        "END\n",
        "unknown variable");
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tnope()\n"
        "END\n",
        "unknown function");
}

static void test_argument_count_and_type(void) {
    expect_type_error(
        "PRIVATE FUNCTION f(n: integer) RETURNS integer:\n"
        "\tRETURN n\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(1, 2))\n"
        "END\n",
        "expects 1 argument");
    expect_type_error(
        "PRIVATE FUNCTION f(n: integer) RETURNS integer:\n"
        "\tRETURN n\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f(\"x\"))\n"
        "END\n",
        "argument type mismatch");
}

static void test_condition_must_be_boolean(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tIF 1:\n"
        "\t\tprint(1)\n"
        "\tEND\n"
        "END\n",
        "must be boolean");
}

static void test_break_outside_loop(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tBREAK\n"
        "END\n",
        "break outside a loop");
}

static void test_no_main(void) {
    expect_type_error(
        "PRIVATE FUNCTION f() RETURNS void:\n"
        "END\n",
        "no main function");
}

static void test_constructor_fields(void) {
    expect_type_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: Point = NEW Point(x: 1)\n"
        "\tprint(p.x)\n"
        "END\n",
        "missing field 'y'");
    expect_type_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: Point = NEW Point(x: 1, z: 2)\n"
        "\tprint(p.x)\n"
        "END\n",
        "has no field 'z'");
}

static void test_recursive_struct_by_value(void) {
    expect_type_error(
        "PRIVATE STRUCTURE Node:\n"
        "\tPUBLIC FIELD next: Node\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "END\n",
        "contains itself by value");
}

static void test_empty_array_needs_annotation(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(len(ARRAY END))\n"
        "END\n",
        "empty array literal");
}

static void test_void_variable(void) {
    expect_type_error(
        "PRIVATE FUNCTION f() RETURNS void:\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE x: void = f()\n"
        "END\n",
        "void is not a valid type");
}

static void test_duplicate_declaration(void) {
    expect_type_error(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE x: integer = 1\n"
        "\tVARIABLE x: integer = 2\n"
        "\tprint(x)\n"
        "END\n",
        "already declared");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_initializer_mismatch_blocks_execution);
    RUN_TEST(test_no_implicit_numeric_conversion);
    RUN_TEST(test_immutable_assignment);
    RUN_TEST(test_missing_return_path);
    RUN_TEST(test_void_return_value);
    RUN_TEST(test_unknown_variable_and_function);
    RUN_TEST(test_argument_count_and_type);
    RUN_TEST(test_condition_must_be_boolean);
    RUN_TEST(test_break_outside_loop);
    RUN_TEST(test_no_main);
    RUN_TEST(test_constructor_fields);
    RUN_TEST(test_recursive_struct_by_value);
    RUN_TEST(test_empty_array_needs_annotation);
    RUN_TEST(test_void_variable);
    RUN_TEST(test_duplicate_declaration);
    return UNITY_END();
}
