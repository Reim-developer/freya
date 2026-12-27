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
        "private function fib(n: integer) returns integer:\n"
        "\tif n < 2:\n"
        "\t\treturn n\n"
        "\tend\n"
        "\treturn fib(n - 1) + fib(n - 2)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(fib(20))\n"
        "end\n",
        1, 1);
    RunResult general = run_source_options(
        "private function shout(words: string[]) returns string:\n"
        "\tmutable variable joined: string = \"\"\n"
        "\tfor word: string in words:\n"
        "\t\tjoined = joined + word + \"!\"\n"
        "\tend\n"
        "\treturn joined\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(shout([\"a\", \"b\"]))\n"
        "end\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT(0, scalar.status);
    TEST_ASSERT_EQUAL_STRING("6765\n", scalar.output);
    TEST_ASSERT_EQUAL_INT(0, general.status);
    TEST_ASSERT_EQUAL_STRING("a!b!\n", general.output);
}
