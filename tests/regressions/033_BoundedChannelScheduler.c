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
   emulated CI runners where an absolute bound is meaningless.
   Each size runs three times and the ratio uses the minima:
   the test binary runs beside dozens of parallel Bazel tests,
   and a single contended run inflates one side of the ratio
   (the Windows MSVC 2022 job failed exactly that way), while
   the minimum of three tracks the uncontended cost. */
static double run_senders(int count, RunResult *result) {
    char source[2048];
    clock_t start;
    snprintf(source, sizeof source,
             "IMPORT std::asynchronous FROM std AS asynchronous\n"
             "PRIVATE ASYNCHRONOUS FUNCTION worker(channel: Channel OF integer, value: integer) RETURNS Future OF void:\n"
             "\tAWAIT asynchronous::yield_now()\n"
             "\tVARIABLE sent: boolean = AWAIT asynchronous::send OF integer(channel, value)\n"
             "END FUNCTION worker\n"
             "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF integer:\n"
             "\tVARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: 64)\n"
             "\tMUTABLE VARIABLE i: integer = 0\n"
             "\tWHILE i LESS THAN %d:\n"
             "\t\tVARIABLE task: Task OF void = spawn(worker(channel, i))\n"
             "\t\tBIND i + 1 TO i\n"
             "\tEND\n"
             "\tMUTABLE VARIABLE total: integer = 0\n"
             "\tBIND 0 TO i\n"
             "\tWHILE i LESS THAN %d:\n"
             "\t\tMATCH AWAIT asynchronous::recv OF integer(channel):\n"
             "\t\t\tCASE Some(value):\n"
             "\t\t\t\tBIND total + value TO total\n"
             "\t\t\tEND\n"
             "\t\t\tCASE None:\n"
             "\t\t\t\tRETURN total\n"
             "\t\t\tEND\n"
             "\t\tEND\n"
             "\t\tBIND i + 1 TO i\n"
             "\tEND\n"
             "\tRETURN total\n"
             "END FUNCTION run\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tprint(block_on(run()))\n"
             "END FUNCTION main\n",
             count, count);
    start = clock();
    *result = run_source(source);
    return (double)(clock() - start) / (double)CLOCKS_PER_SEC;
}

void test_regression_033_bounded_channel_scheduler(void) {
    double small_time = 0.0;
    double large_time = 0.0;
    int attempt;
    for (attempt = 0; attempt < 3; attempt++) {
        RunResult small;
        RunResult large;
        double elapsed = run_senders(1000, &small);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, small.status,
                                      small.diagnostics);
        TEST_ASSERT_EQUAL_STRING("499500\n", small.output);
        if (attempt == 0 || elapsed < small_time) {
            small_time = elapsed;
        }
        elapsed = run_senders(4000, &large);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, large.status,
                                      large.diagnostics);
        TEST_ASSERT_EQUAL_STRING("7998000\n", large.output);
        if (attempt == 0 || elapsed < large_time) {
            large_time = elapsed;
        }
    }
    /* Linear scaling costs about four times the small run;
       quadratic costs about sixteen. Ten is the midpoint, with
       a second of slack for fixed startup and timer noise. */
    TEST_ASSERT_TRUE_MESSAGE(
        large_time < small_time * 10.0 + 1.0,
        "bounded-channel scheduler regressed to quadratic");
}
