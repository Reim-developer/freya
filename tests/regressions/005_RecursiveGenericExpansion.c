#include "unity.h"
#include "../test_util.h"

/* Regression: recursive generic expansion f<T> calling f<Box<T>> was
   compiled into a runtime recursion cycle instead of a compile-time
   diagnostic, because mangled names erased nesting depth and long
   names truncated, so distinct instantiations deduplicated into one. */
void test_regression_005_recursive_generic_expansion(void) {
    RunResult result = run_source(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE b: Box OF T = NEW Box OF T(value: value)\n"
        "\tRETURN f OF (Box OF T)(b)\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF integer(1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "nested too deeply"),
        result.diagnostics);
}
