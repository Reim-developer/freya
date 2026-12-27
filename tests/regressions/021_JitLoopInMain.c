#include "unity.h"
#include "../test_util.h"

/* Regression: main is entered once, so its call count never
   reached the JIT hotness threshold and a hot loop written
   directly in main ran on the bytecode VM for the whole program,
   while the same loop in a helper function compiled. A main
   containing a loop (a backward jump) now compiles eagerly on
   entry at the default threshold. Observable behavior is
   unchanged: output, diagnostics (including the error span
   inside the loop), and the recursion limit through a
   recursively called main agree with --no-jit, and --no-jit
   still compiles nothing. */
void test_regression_021_jit_loop_in_main(void) {
    const char *loop =
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..100000:\n"
        "\t\ttotal += i % 7\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    const char *error =
        "private function main() returns void:\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..10:\n"
        "\t\ttotal += 10 / (3 - i)\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n";
    const char *recursion =
        "private function main() returns void:\n"
        "\tfor i: integer in 0..1:\n"
        "\t\tmain()\n"
        "\tend\n"
        "end\n";
    RunResult jit =
        run_source_options(loop, 1, FREYA_JIT_DEFAULT_THRESHOLD);
    RunResult plain = run_source_options(loop, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING("299995\n", jit.output);
    TEST_ASSERT_EQUAL_INT(plain.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.diagnostics, jit.diagnostics);
#if FREYA_JIT_SUPPORTED
    /* The loop is in main and no other function exists, so the
       compiled function can only be main itself. */
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "loop in main did not compile");
    TEST_ASSERT_TRUE(jit.stats.jit_calls >= 1);
#endif
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_compiled);
    TEST_ASSERT_EQUAL_UINT(0, plain.stats.jit_calls);

    jit = run_source_options(error, 1, FREYA_JIT_DEFAULT_THRESHOLD);
    plain = run_source_options(error, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "division by zero"));
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "test.frey:4:"));
    TEST_ASSERT_EQUAL_INT(plain.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.diagnostics, jit.diagnostics);

    jit = run_source_options(recursion, 1,
                             FREYA_JIT_DEFAULT_THRESHOLD);
    plain = run_source_options(recursion, 0, 1);
    TEST_ASSERT_EQUAL_INT(1, jit.status);
    TEST_ASSERT_NOT_NULL(strstr(jit.diagnostics, "recursion limit"));
    TEST_ASSERT_EQUAL_INT(plain.status, jit.status);
    TEST_ASSERT_EQUAL_STRING(plain.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(plain.diagnostics, jit.diagnostics);
}
