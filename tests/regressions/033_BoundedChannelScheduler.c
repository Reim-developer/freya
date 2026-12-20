#include "unity.h"
#include "../test_util.h"

#include <time.h>

/* Regression: block_on polled every waiting async_send on
   every turn, and requeueing by retain/release buffered each
   waiting future as a possible cycle root, so 2000 senders on
   a capacity-64 channel took seconds (quadratic in senders).
   The scheduler now polls one sender per channel per turn,
   defers the rest without polling, and moves queue references
   instead of retain/release. The bound is generous so slow CI
   machines pass; the old code needed roughly an order of
   magnitude longer at this size. */
void test_regression_033_bounded_channel_scheduler(void) {
    clock_t start = clock();
    RunResult result = run_source(
        "async function worker(channel: Channel<int>, "
        "value: int) -> Future<void>:\n"
        "\tawait std.async_yield()\n"
        "\tlet sent: bool = await std.async_send(channel, value)\n"
        "end\n"
        "async function run() -> Future<int>:\n"
        "\tlet channel: Channel<int> = std.channel<int>(64)\n"
        "\tvar i: int = 0\n"
        "\twhile i < 4000:\n"
        "\t\tlet task: Task<void> = "
        "std.spawn(worker(channel, i))\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tvar total: int = 0\n"
        "\ti = 0\n"
        "\twhile i < 4000:\n"
        "\t\tmatch await std.async_recv(channel):\n"
        "\t\t\tSome(value):\n"
        "\t\t\t\ttotal = total + value\n"
        "\t\t\tend\n"
        "\t\t\tNone:\n"
        "\t\t\t\treturn total\n"
        "\t\t\tend\n"
        "\t\tend\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\treturn total\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(std.block_on(run()))\n"
        "end\n");
    double elapsed =
        (double)(clock() - start) / (double)CLOCKS_PER_SEC;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7998000\n", result.output);
    TEST_ASSERT_TRUE_MESSAGE(
        elapsed < 5.0,
        "bounded-channel scheduler regressed to quadratic");
}
