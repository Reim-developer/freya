#include "../test_util.h"
#include "unity.h"

/* Regression: the shift token >> broke nested generic types such as
   Box<Box<integer>> because the lexer produced one >> token where the
   parser expected two closing angle brackets. */
void test_regression_007_nested_generic_shift_token(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private generic function wrap(value: T) where T: typing::AnyType returns Box<T>:\n"
        "\treturn new Box<T>(value: value)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable boxed: Box<Box<integer>> = wrap<Box<integer>>(\n"
        "\t\tnew Box<integer>(value: 42))\n"
        "\tprint(boxed.value.value)\n"
        "\tprint(256 >> 2)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n64\n", result.output);
}
