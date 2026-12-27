#include "unity.h"
#include "../test_util.h"

#include <stdio.h>
#include <time.h>

/* Regression: block_on polled every waiting async_send on
   every turn, and requeueing by retain/release buffered each
   waiting future as a possible cycle root, so senders on a
   bounded channel cost quadratic time in the sender count.
   Waiting senders and receivers now sit in per-channel FIFO
   waiter queues and only the head of each direction is
   rechecked, and queue references move instead of
   retain/release.

   The assertion is a scaling ratio, not an absolute bound:
   quadrupling the senders must cost well under the sixteen
   times a quadratic scheduler pays, on any machine, including
   emulated CI runners where an absolute bound is meaningless. */
static double run_senders(int count, RunResult *result) {
    char source[2048];
    clock_t start;
    snprintf(source, sizeof source,
             "import std::asynchronous from std as asynchronous\n"
             "private asynchronous function worker(channel: Channel<integer>, "
             "value: integer) returns Future<void>:\n"
             "\tawait asynchronous::yield_now()\n"
             "\tvariable sent: boolean = "
             "await asynchronous::send<integer>(channel, value)\n"
             "end\n"
             "private asynchronous function run() returns Future<integer>:\n"
             "\tvariable channel: Channel<integer> = "
             "new Channel<integer>(capacity: 64)\n"
             "\tmutable variable i: integer = 0\n"
             "\twhile i < %d:\n"
             "\t\tvariable task: Task<void> = "
             "spawn(worker(channel, i))\n"
             "\t\ti = i + 1\n"
             "\tend\n"
             "\tmutable variable total: integer = 0\n"
             "\ti = 0\n"
             "\twhile i < %d:\n"
             "\t\tmatch await asynchronous::recv<integer>(channel):\n"
             "\t\t\tcase Some(value):\n"
             "\t\t\t\ttotal = total + value\n"
             "\t\t\tend\n"
             "\t\t\tcase None:\n"
             "\t\t\t\treturn total\n"
             "\t\t\tend\n"
             "\t\tend\n"
             "\t\ti = i + 1\n"
             "\tend\n"
             "\treturn total\n"
             "end\n"
             "private function main() returns void:\n"
             "\tprint(block_on(run()))\n"
             "end\n",
             count, count);
    start = clock();
    *result = run_source(source);
    return (double)(clock() - start) / (double)CLOCKS_PER_SEC;
}

void test_regression_033_bounded_channel_scheduler(void) {
    RunResult small;
    RunResult large;
    double small_time = run_senders(1000, &small);
    double large_time = run_senders(4000, &large);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, small.status,
                                  small.diagnostics);
    TEST_ASSERT_EQUAL_STRING("499500\n", small.output);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, large.status,
                                  large.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7998000\n", large.output);
    /* Linear scaling costs about four times the small run;
       quadratic costs about sixteen. Ten is the midpoint, with
       a second of slack for fixed startup and timer noise. */
    TEST_ASSERT_TRUE_MESSAGE(
        large_time < small_time * 10.0 + 1.0,
        "bounded-channel scheduler regressed to quadratic");
}
