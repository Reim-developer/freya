#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: pending spawned tasks still drop at
   outermost block_on exit on the libuv reactor. A spawned
   minute-long sleep does not keep the loop alive, its
   deferred cleanup runs exactly once, no background
   executor resumes it during a later block_on, and the
   later block_on still runs its own timer. Parking with
   UV_RUN_DEFAULT would swallow the spawned task and take
   a minute; the elapsed bound is the teeth. */

static int64_t elapsed_ms_since(struct timespec start) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)(now.tv_sec - start.tv_sec) * 1000 +
           (now.tv_nsec - start.tv_nsec) / 1000000;
}

void test_regression_153_spawned_drop_reactor(void) {
    struct timespec start;
    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<void>:\n"
        "\tdefer print(\"defer dropped\")\n"
        "\tawait asynchronous::sleep(60000)\n"
        "\tprint(\"never\")\n"
        "end\n"
        "private asynchronous function quick() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(10)\n"
        "\treturn 7\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable task: Task<void> = spawn(slow())\n"
        "\tprint(block_on(quick()))\n"
        "\tprint(block_on(quick()))\n"
        "\tprint(\"main done\")\n"
        "end\n",
        "defer dropped\n7\n7\nmain done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
}
