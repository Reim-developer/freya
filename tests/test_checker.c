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
        "private function main() returns void:\n"
        "\tprint(\"before\")\n"
        "\tvariable x: integer = \"nope\"\n"
        "\tprint(x)\n"
        "end\n",
        "expected integer, found string");
}

static void test_no_implicit_numeric_conversion(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tprint(1 + 2.5)\n"
        "end\n",
        "no implicit conversion");
}

static void test_immutable_assignment(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tvariable x: integer = 1\n"
        "\tx = 2\n"
        "end\n",
        "immutable");
}

static void test_missing_return_path(void) {
    expect_type_error(
        "private function f(n: integer) returns integer:\n"
        "\tif n > 0:\n"
        "\t\treturn n\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1))\n"
        "end\n",
        "may finish without returning");
}

static void test_void_return_value(void) {
    expect_type_error(
        "private function f() returns void:\n"
        "\treturn 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tf()\n"
        "end\n",
        "returns void");
}

static void test_unknown_variable_and_function(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tprint(nope)\n"
        "end\n",
        "unknown variable");
    expect_type_error(
        "private function main() returns void:\n"
        "\tnope()\n"
        "end\n",
        "unknown function");
}

static void test_argument_count_and_type(void) {
    expect_type_error(
        "private function f(n: integer) returns integer:\n"
        "\treturn n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(1, 2))\n"
        "end\n",
        "expects 1 argument");
    expect_type_error(
        "private function f(n: integer) returns integer:\n"
        "\treturn n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f(\"x\"))\n"
        "end\n",
        "argument type mismatch");
}

static void test_condition_must_be_boolean(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tif 1:\n"
        "\t\tprint(1)\n"
        "\tend\n"
        "end\n",
        "must be boolean");
}

static void test_break_outside_loop(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tbreak\n"
        "end\n",
        "break outside a loop");
}

static void test_no_main(void) {
    expect_type_error(
        "private function f() returns void:\n"
        "end\n",
        "no main function");
}

static void test_constructor_fields(void) {
    expect_type_error(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Point(x: 1)\n"
        "\tprint(p.x)\n"
        "end\n",
        "missing field 'y'");
    expect_type_error(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Point(x: 1, z: 2)\n"
        "\tprint(p.x)\n"
        "end\n",
        "has no field 'z'");
}

static void test_recursive_struct_by_value(void) {
    expect_type_error(
        "private structure Node:\n"
        "\tpublic field next: Node\n"
        "end\n"
        "private function main() returns void:\n"
        "end\n",
        "contains itself by value");
}

static void test_empty_array_needs_annotation(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tprint(len([]))\n"
        "end\n",
        "empty array literal");
}

static void test_void_variable(void) {
    expect_type_error(
        "private function f() returns void:\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable x: void = f()\n"
        "end\n",
        "void is not a valid type");
}

static void test_duplicate_declaration(void) {
    expect_type_error(
        "private function main() returns void:\n"
        "\tvariable x: integer = 1\n"
        "\tvariable x: integer = 2\n"
        "\tprint(x)\n"
        "end\n",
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
