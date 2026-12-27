#include "unity.h"
#include "../test_util.h"

/* Regression: recursive generic expansion f<T> calling f<Box<T>> was
   compiled into a runtime recursion cycle instead of a compile-time
   diagnostic, because mangled names erased nesting depth and long
   names truncated, so distinct instantiations deduplicated into one. */
void test_regression_005_recursive_generic_expansion(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private generic function f(value: T) where T: typing::AnyType returns integer:\n"
        "\tvariable b: Box<T> = new Box<T>(value: value)\n"
        "\treturn f<Box<T>>(b)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f<integer>(1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "nested too deeply"),
        result.diagnostics);
}
