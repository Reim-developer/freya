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
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<integer>:\n"
        "\tdefer print(\"defer slow\")\n"
        "\tawait asynchronous::sleep(60000)\n"
        "\treturn 1\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable task: Task<integer> = spawn(slow())\n"
        "\tawait asynchronous::sleep(20)\n"
        "\tprint(task.cancel())\n"
        "\tprint(task.cancel())\n"
        "\tawait asynchronous::sleep(20)\n"
        "\tprint(\"run done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"main done\")\n"
        "end\n",
        "true\nfalse\ndefer slow\nrun done\nmain done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<void>:\n"
        "\tdefer print(\"defer huge\")\n"
        "\tawait asynchronous::sleep(9223372036854775807)\n"
        "\tprint(\"never\")\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable task: Task<void> = spawn(slow())\n"
        "\tawait asynchronous::sleep(20)\n"
        "\tprint(task.cancel())\n"
        "\tawait asynchronous::sleep(20)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"done\")\n"
        "end\n",
        "true\ndefer huge\ndone\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
}
