#include "../test_util.h"
#include "unity.h"

/* Regression: the shift token >> broke nested generic types such as
   Box<Box<int>> because the lexer produced one >> token where the
   parser expected two closing angle brackets. */
void test_regression_007_nested_generic_shift_token(void) {
    RunResult result = run_source(
        "struct Box<T>:\n"
        "\tvalue: T\n"
        "end\n"
        "function wrap<T>(value: T) -> Box<T>:\n"
        "\treturn Box<T> { value: value }\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet boxed: Box<Box<int>> = wrap<Box<int>>(\n"
        "\t\tBox<int> { value: 42 })\n"
        "\tprint(boxed.value.value)\n"
        "\tprint(256 >> 2)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n64\n", result.output);
}
