#include "unity.h"
#include "../test_util.h"

/* Regression: a class member written 'generator' or 'static
   generator' without the following 'function' keyword pushed
   no method, and the class parser then read the last method
   of an empty vector, underflowing the index and segfaulting.
   Found by the libFuzzer front end; the minimized seed is in
   fuzz/corpus/class_generator_without_function.frey. Both
   programs below segfaulted before the fix and are plain
   diagnostics now. */

void test_regression_145_class_generator_without_function(void) {
    RunResult result = run_source(
        "PRIVATE CLASS C:\n"
        "\tPUBLIC GENERATOR foo() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND CLASS C\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    result = run_source(
        "PRIVATE CLASS C:\n"
        "\tPUBLIC STATIC GENERATOR foo() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND CLASS C\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
}
