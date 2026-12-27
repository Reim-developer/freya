#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: cancelling a task parked on async::sleep
   stops its one-shot uv_timer instead of leaving the
   reactor parked until the deadline. The deferred cleanup
   runs exactly once at the cancellation point, the second
   cancel reports false, block_on returns promptly, and a
   sleep of INT64_MAX milliseconds neither overflows into
   the past nor completes at once. The elapsed bound is
   the teeth: a timer that is not cancelled makes the
   first program take a minute. */

static int64_t elapsed_ms_since(struct timespec start) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)(now.tv_sec - start.tv_sec) * 1000 +
           (now.tv_nsec - start.tv_nsec) / 1000000;
}

void test_regression_149_timer_cancel_reactor(void) {
    struct timespec start;
    timespec_get(&start, TIME_UTC);
    expect_output(
        "IMPORT std::asynchronous FROM std AS asynchronous\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS Future OF integer:\n"
        "\tDEFER print(\"defer slow\")\n"
        "\tAWAIT asynchronous::sleep(60000)\n"
        "\tRETURN 1\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF void:\n"
        "\tVARIABLE task: Task OF integer = spawn(slow())\n"
        "\tAWAIT asynchronous::sleep(20)\n"
        "\tprint(task.cancel())\n"
        "\tprint(task.cancel())\n"
        "\tAWAIT asynchronous::sleep(20)\n"
        "\tprint(\"run done\")\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n",
        "true\n"
        "false\n"
        "defer slow\n"
        "run done\n"
        "main done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    timespec_get(&start, TIME_UTC);
    expect_output(
        "IMPORT std::asynchronous FROM std AS asynchronous\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS Future OF void:\n"
        "\tDEFER print(\"defer huge\")\n"
        "\tAWAIT asynchronous::sleep(9223372036854775807)\n"
        "\tprint(\"never\")\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF void:\n"
        "\tVARIABLE task: Task OF void = spawn(slow())\n"
        "\tAWAIT asynchronous::sleep(20)\n"
        "\tprint(task.cancel())\n"
        "\tAWAIT asynchronous::sleep(20)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        "true\n"
        "defer huge\n"
        "done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
}
