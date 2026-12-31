#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: pending detached tasks still drop at
   outermost block_on_task exit on the libuv reactor. A spawned
   minute-long sleep does not keep the loop alive, its
   deferred cleanup runs exactly once, no background
   executor resumes it during a later block_on_task, and the
   later block_on_task still runs its own timer. Parking with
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
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tDEFER print(\"defer dropped\")\n"
        "\tAWAIT asynchronous::sleep(60000)\n"
        "\tprint(\"never\")\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "\tRETURN 7\n"
        "END FUNCTION quick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(slow())\n"
        "\tdetach_task(task)\n"
        "\tprint(block_on_task(quick()))\n"
        "\tprint(block_on_task(quick()))\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n",
        "defer dropped\n"
        "7\n"
        "7\n"
        "main done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
}
