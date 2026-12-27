#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: cross-thread channel readiness wakes the
   parked VM through its registered uv_async interest, in
   both directions. An async receive parked in block_on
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
        "import std::asynchronous from std as asynchronous\n"
        "import std::time from std as time\n"
        "private asynchronous function waiter(ch: Channel<integer>)"
        " returns Future<integer>:\n"
        "\tvariable value: Option<integer> ="
        " await asynchronous::recv<integer>(ch)\n"
        "\treturn value.value_or(-1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> ="
        " new Channel<integer>(capacity: unbounded)\n"
        "\tvariable producer: JoinHandle<boolean> ="
        " thread_spawn(anonymous function [capture ch]"
        " () returns boolean:\n"
        "\t\ttime::sleep_ms(50)\n"
        "\t\treturn ch.send(99)\n"
        "\tend)\n"
        "\tprint(block_on(waiter(ch)))\n"
        "\tmatch producer.join():\n"
        "\t\tcase Success(sent):\n"
        "\t\t\tprint(sent)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "99\ntrue\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 5000);

    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "import std::time from std as time\n"
        "private asynchronous function sender(ch: Channel<integer>)"
        " returns Future<boolean>:\n"
        "\treturn await asynchronous::send<integer>(ch, 5)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> ="
        " new Channel<integer>(capacity: 1)\n"
        "\tch.send(1)\n"
        "\tvariable receiver: JoinHandle<integer> ="
        " thread_spawn(anonymous function [capture ch]"
        " () returns integer:\n"
        "\t\ttime::sleep_ms(50)\n"
        "\t\tvariable first: Option<integer> = ch.recv()\n"
        "\t\tvariable second: Option<integer> = ch.recv()\n"
        "\t\treturn first.value_or(0) * 10 +"
        " second.value_or(0)\n"
        "\tend)\n"
        "\tprint(block_on(sender(ch)))\n"
        "\tmatch receiver.join():\n"
        "\t\tcase Success(value):\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "true\n15\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 5000);
}
