#include "unity.h"
#include "../test_util.h"

#include <stdio.h>

/* Regression: block_on_task polled every waiting async_send on
   every turn, and requeueing by retain/release buffered each
   waiting future as a possible cycle root, so senders on a
   bounded channel cost quadratic time in the sender count.
   Waiting senders and receivers now sit in per-channel FIFO
   waiter queues and only the head of each direction is
   rechecked, and queue references move instead of
   retain/release.

   The proof is a poll count, not a clock. FreyaVmStats
   counts every async channel send and receive primitive
   poll, and this program has no timers or reactor races,
   so the count is the same on every run and machine.
   Quadrupling the senders must roughly quadruple the
   polls (linear scheduling), never multiply them by
   sixteen (the quadratic scheduler, which repolled every
   waiting sender on every turn). The absolute bound pins
   the same fact at one size: a constant number of polls
   per sender, where the old scheduler paid thousands. */
static RunResult run_senders(int count) {
    char source[2048];
    snprintf(source, sizeof source,
             "FROM std IMPORT asynchronous\n"
             "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
             "PRIVATE ASYNCHRONOUS FUNCTION worker(IMMUTABLE VALUE channel: Channel OF integer, IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
             "\tAWAIT asynchronous::yield_now()\n"
             "\tIMMUTABLE VALUE VARIABLE sent: boolean = AWAIT asynchronous::send OF integer(channel, value)\n"
             "END FUNCTION worker\n"
             "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
             "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: 64)\n"
             "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
             "\tWHILE i LESS THAN %d:\n"
             "\t\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(worker(channel, i))\n"
             "\t\tdetach_task(task)\n"
             "\t\tBIND i + 1 TO i\n"
             "\tEND\n"
             "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
             "\tBIND 0 TO i\n"
             "\tWHILE i LESS THAN %d:\n"
             "\t\tMATCH AWAIT asynchronous::recv OF integer(channel):\n"
             "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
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
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(block_on_task(run()))\n"
             "END FUNCTION main\n",
             count, count);
    return run_source(source);
}

void test_regression_033_bounded_channel_scheduler(void) {
    RunResult small = run_senders(1000);
    RunResult large;
    char message[160];
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, small.status,
                                  small.diagnostics);
    TEST_ASSERT_EQUAL_STRING("499500\n", small.output);
    large = run_senders(4000);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, large.status,
                                  large.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7998000\n", large.output);
    /* Linear scaling costs about four times the polls;
       quadratic costs about sixteen. Six is clear of the
       linear constant (the capacity-64 fill is a fixed
       offset at both sizes) and far below quadratic. */
    snprintf(message, sizeof message,
             "channel polls grew superlinearly: %zu polls "
             "for 1000 senders, %zu for 4000",
             small.stats.channel_primitive_polls,
             large.stats.channel_primitive_polls);
    TEST_ASSERT_TRUE_MESSAGE(
        large.stats.channel_primitive_polls <
            small.stats.channel_primitive_polls * 6,
        message);
    /* Ten polls per sender and receiver pair is a loose
       linear constant: each send polls once at first, once
       when its queue head is rechecked after a receive, and
       the failed head rechecks charge one per turn, with
       the receives counted the same way. The quadratic
       scheduler paid roughly the waiter count per turn. */
    snprintf(message, sizeof message,
             "channel polls are not a linear constant: %zu "
             "polls for 4000 senders",
             large.stats.channel_primitive_polls);
    TEST_ASSERT_TRUE_MESSAGE(
        large.stats.channel_primitive_polls < 4000 * 10,
        message);
}
