#include "../test_util.h"
#include "unity.h"

/* Regression: a struct field holding a closure could not be called
   with method-call syntax, and an array of functions had no type
   spelling distinct from a function returning an array. */
void test_regression_011_function_field_call(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC FIELD callback: Function(integer) RETURNS integer\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE fns: ARRAY OF (Function(integer) RETURNS integer) = ARRAY ANONYMOUS FUNCTION (x: integer) RETURNS integer THEN x + 1 END\n"
        "\tVARIABLE holder: Holder = NEW Holder(callback: fns AT 0)\n"
        "\tprint(holder.callback(41))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
