#include "../test_util.h"
#include "unity.h"

/* Regression: the shift token >> broke nested generic types such as
   Box<Box<integer>> because the lexer produced one >> token where the
   parser expected two closing angle brackets. */
void test_regression_007_nested_generic_shift_token(void) {
    RunResult result = run_source(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE GENERIC FUNCTION wrap(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Box OF T:\n"
        "\tRETURN NEW Box OF T(value: value)\n"
        "END FUNCTION wrap\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE boxed: Box OF (Box OF integer) = wrap OF (Box OF integer)(\n"
        "\t\tNEW Box OF integer(value: 42))\n"
        "\tprint(boxed.value.value)\n"
        "\tprint(256 >> 2)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n64\n", result.output);
}
