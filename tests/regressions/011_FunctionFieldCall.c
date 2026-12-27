#include "../test_util.h"
#include "unity.h"

/* Regression: a struct field holding a closure could not be called
   with method-call syntax, and an array of functions had no type
   spelling distinct from a function returning an array. */
void test_regression_011_function_field_call(void) {
    RunResult result = run_source(
        "private structure Holder:\n"
        "\tpublic field callback: Function(integer) returns integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable fns: (Function(integer) returns integer)[] = "
        "[anonymous function (x: integer) returns integer => x + 1]\n"
        "\tvariable holder: Holder = new Holder(callback: fns[0])\n"
        "\tprint(holder.callback(41))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
