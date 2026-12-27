#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: VM destroy with pending reactor work. A
   spawned sleep and a spawned select with a minute-long
   after arm are still pending when main returns: their
   deferred cleanups run once at the outermost block_on
   drop, the select unregisters its channel interest, every
   timer handle closes, and the loop closes clean instead
   of waiting out the deadlines or failing UV_EBUSY. A
   producer thread that sends after the waiting VM has
   finished wakes nobody and cannot touch the dead reactor:
   the value stays queued for a later receiver. */

static int64_t elapsed_ms_since(struct timespec start) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)(now.tv_sec - start.tv_sec) * 1000 +
           (now.tv_nsec - start.tv_nsec) / 1000000;
}

void test_regression_150_destroy_pending_reactor(void) {
    struct timespec start;
    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<void>:\n"
        "\tdefer print(\"defer sleep\")\n"
        "\tawait asynchronous::sleep(60000)\n"
        "\tprint(\"never sleep\")\n"
        "end\n"
        "private asynchronous function selecting(ch: Channel<integer>)"
        " returns Future<void>:\n"
        "\tdefer print(\"defer select\")\n"
        "\tselect:\n"
        "\t\tcase value = ch.recv():\n"
        "\t\t\tprint(value.value_or(-1))\n"
        "\t\tend\n"
        "\t\tcase after(60000):\n"
        "\t\t\tprint(\"never select\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private asynchronous function quick() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(10)\n"
        "\treturn 7\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> ="
        " new Channel<integer>(capacity: unbounded)\n"
        "\tvariable a: Task<void> = spawn(slow())\n"
        "\tvariable b: Task<void> = spawn(selecting(ch))\n"
        "\tprint(block_on(quick()))\n"
        "\tprint(\"main done\")\n"
        "end\n",
        "defer sleep\ndefer select\n7\nmain done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    /* The producer sends after block_on returned and the
       spawned receiver was dropped; the blocking receive
       still gets the value, and VM finish then clears the
       leftover waiter and its interest. */
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "import std::time from std as time\n"
        "private asynchronous function waiter(ch: Channel<integer>)"
        " returns Future<integer>:\n"
        "\tvariable value: Option<integer> ="
        " await asynchronous::recv<integer>(ch)\n"
        "\treturn value.value_or(-1)\n"
        "end\n"
        "private asynchronous function quick() returns Future<void>:\n"
        "\tawait asynchronous::sleep(10)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> ="
        " new Channel<integer>(capacity: unbounded)\n"
        "\tvariable producer: JoinHandle<boolean> ="
        " thread_spawn(anonymous function [capture ch]"
        " () returns boolean:\n"
        "\t\ttime::sleep_ms(100)\n"
        "\t\treturn ch.send(77)\n"
        "\tend)\n"
        "\tvariable task: Task<integer> = spawn(waiter(ch))\n"
        "\tblock_on(quick())\n"
        "\tprint(\"dropped\")\n"
        "\tvariable value: Option<integer> = ch.recv()\n"
        "\tprint(value.value_or(-1))\n"
        "\tmatch producer.join():\n"
        "\t\tcase Success(sent):\n"
        "\t\t\tprint(sent)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "dropped\n77\ntrue\n");
}
