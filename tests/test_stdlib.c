#define _POSIX_C_SOURCE 200809L

#include "unity.h"
#include "test_util.h"

#include <stdlib.h>

void setUp(void) {}
void tearDown(void) {}

static void test_env_and_args(void) {
    RunResult result;
#if defined(_WIN32)
    _putenv_s("FREYA_TEST_ENV", "yes");
#else
    setenv("FREYA_TEST_ENV", "yes", 1);
#endif
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH env(\"FREYA_TEST_ENV\"):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"missing\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH env(\"FREYA_TEST_ENV_ABSENT\"):\n"
        "\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"missing\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(len(args()))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("yes\nmissing\n0\n", result.output);
}

static void test_random_deterministic(void) {
    RunResult result = run_source(
        "FROM std IMPORT random\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\trandom::seed(42)\n"
        "\tprint(random::integer(1, 100))\n"
        "\tprint(random::integer(1, 100))\n"
        "\trandom::seed(42)\n"
        "\tprint(random::integer(1, 100))\n"
        "\tprint(random::integer(1, 100))\n"
        "\tprint(random::integer(7, 7))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    /* Same seed, same sequence; exact values pin the algorithm. */
    TEST_ASSERT_EQUAL_STRING("1\n99\n1\n99\n7\n", result.output);
}

static void test_time_and_sleep(void) {
    RunResult result = run_source(
        "FROM std IMPORT time\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE start: float = time::now()\n"
        "\ttime::sleep_ms(1)\n"
        "\tprint(time::now() GREATER THAN OR EQUAL start)\n"
        "\tprint(start GREATER THAN 1000000000.0)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\n", result.output);
}

static void test_file_error_is_result(void) {
    RunResult result = run_source(
        "FROM std IMPORT fs\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH fs::read(\"/nonexistent/freya-test-file\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE content):\n"
        "\t\t\tprint(content)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.output, "/nonexistent/freya-test-file: "));
}

static void test_exit_code_and_divergence(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION pick(IMMUTABLE VALUE flag: boolean) RETURNS IMMUTABLE VALUE integer:\n"
        "\tIF flag:\n"
        "\t\texit(3)\n"
        "\tEND\n"
        "\tRETURN 1\n"
        "END FUNCTION pick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(pick(TRUE))\n"
        "\tprint(\"unreachable\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(3, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_EQUAL_STRING("", result.diagnostics);
}

static void test_unknown_std_function(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(std.nope())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "module access uses"));
}

static void test_std_wrong_arguments(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(env(1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "mismatch"));
}

static void test_text_file_functions_jit_and_vm_agree(void) {
    /* Hot enough to compile under the JIT; both modes must agree
       on the new std ids and their Result shapes. The paths do not
       exist, so every call is a Failure on every platform. */
    const char *source =
        "FROM std IMPORT fs\n"
        "PRIVATE FUNCTION probe() RETURNS IMMUTABLE VALUE integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..200:\n"
        "\t\tIF fs::read_text(\"/nonexistent/freya-text\").is_failure():\n"
        "\t\t\tBIND total + 1 TO total\n"
        "\t\tEND\n"
        "\t\tIF fs::write_text(\"/nonexistent/freya-text\", \"x\\n\").is_failure():\n"
        "\t\t\tBIND total + 1 TO total\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tRETURN total\n"
        "END FUNCTION probe\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(probe())\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT(0, jit.status);
    TEST_ASSERT_EQUAL_INT(0, vm.status);
    TEST_ASSERT_EQUAL_STRING("400\n", jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_env_and_args);
    RUN_TEST(test_random_deterministic);
    RUN_TEST(test_time_and_sleep);
    RUN_TEST(test_file_error_is_result);
    RUN_TEST(test_exit_code_and_divergence);
    RUN_TEST(test_unknown_std_function);
    RUN_TEST(test_std_wrong_arguments);
    RUN_TEST(test_text_file_functions_jit_and_vm_agree);
    return UNITY_END();
}
