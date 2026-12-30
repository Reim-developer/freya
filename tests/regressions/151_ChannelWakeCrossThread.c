#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: cross-thread channel readiness wakes the
   parked VM through its registered uv_async interest, in
   both directions. An async receive parked in block_on_task
   wakes when a producer thread sends, and an async send
   parked on a full bounded channel wakes when a receiver
   thread takes a value. Neither direction polls and
   neither waits for a timer: the elapsed bound is the
   teeth, since a lost wakeup hangs until it expires. */

static int64_t elapsed_ms_since(struct timespec start) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)(now.tv_sec - start.tv_sec) * 1000 +
           (now.tv_nsec - start.tv_nsec) / 1000000;
}

void test_regression_151_channel_wake_cross_thread(void) {
    struct timespec start;
    timespec_get(&start, TIME_UTC);
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT time\n"
        "PRIVATE ASYNCHRONOUS FUNCTION waiter(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = AWAIT asynchronous::recv OF integer(ch)\n"
        "\tRETURN value.value_or(-1)\n"
        "END FUNCTION waiter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE producer: JoinHandle OF boolean = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\ttime::sleep_ms(50)\n"
        "\t\tRETURN ch.send(99)\n"
        "\tEND)\n"
        "\tprint(block_on_task(waiter(ch)))\n"
        "\tMATCH producer.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE sent):\n"
        "\t\t\tprint(sent)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "99\ntrue\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 5000);

    timespec_get(&start, TIME_UTC);
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT time\n"
        "PRIVATE ASYNCHRONOUS FUNCTION sender(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF boolean:\n"
        "\tRETURN AWAIT asynchronous::send OF integer(ch, 5)\n"
        "END FUNCTION sender\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tch.send(1)\n"
        "\tIMMUTABLE VALUE VARIABLE receiver: JoinHandle OF integer = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE integer:\n"
        "\t\ttime::sleep_ms(50)\n"
        "\t\tIMMUTABLE VALUE VARIABLE first: Maybe OF integer = ch.recv()\n"
        "\t\tIMMUTABLE VALUE VARIABLE second: Maybe OF integer = ch.recv()\n"
        "\t\tRETURN first.value_or(0) * 10 + second.value_or(0)\n"
        "\tEND)\n"
        "\tprint(block_on_task(sender(ch)))\n"
        "\tMATCH receiver.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "true\n15\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 5000);
}
