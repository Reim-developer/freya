#include "unity.h"
#include "../test_util.h"

/* Regression: under UBSan every JIT invocation segfaulted before
   entering generated code. The function sanitizer verifies a
   type hash stored just before the callee entry point, and
   generated code carries no such metadata, so the check read the
   byte before the code mapping. The two VM functions that call
   into generated code now opt out of that one check. Forcing the
   JIT threshold to 1 exercises both the scalar and the general
   entry paths; under the sanitizer configs this test crashed the
   whole binary before the fix. */
void test_regression_016_jit_entry_under_ubsan(void) {
    RunResult scalar = run_source_options(
        "PRIVATE FUNCTION fib(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF n LESS THAN 2:\n"
        "\t\tRETURN n\n"
        "\tEND\n"
        "\tRETURN fib(n - 1) + fib(n - 2)\n"
        "END FUNCTION fib\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(fib(20))\n"
        "END FUNCTION main\n",
        1, 1);
    RunResult general = run_source_options(
        "PRIVATE FUNCTION shout(IMMUTABLE VALUE words: ARRAY OF string) RETURNS IMMUTABLE VALUE string:\n"
        "\tMUTABLE VALUE VARIABLE joined: string = EMPTY STRING\n"
        "\tFOR IMMUTABLE VALUE word: string IN words:\n"
        "\t\tBIND joined + word + \"!\" TO joined\n"
        "\tEND\n"
        "\tRETURN joined\n"
        "END FUNCTION shout\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(shout(ARRAY \"a\", \"b\" END))\n"
        "END FUNCTION main\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT(0, scalar.status);
    TEST_ASSERT_EQUAL_STRING("6765\n", scalar.output);
    TEST_ASSERT_EQUAL_INT(0, general.status);
    TEST_ASSERT_EQUAL_STRING("a!b!\n", general.output);
}
