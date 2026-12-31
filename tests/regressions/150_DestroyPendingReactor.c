#include "../test_util.h"
#include "unity.h"

#include <time.h>

/* Regression: VM destroy with pending reactor work. A
   spawned sleep and a spawned select with a minute-long
   after arm are still pending when main returns: their
   deferred cleanups run once when the detached tasks are
   cancelled at the outermost block_on_task return, the select unregisters its channel interest, every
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
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tDEFER print(\"defer sleep\")\n"
        "\tAWAIT asynchronous::sleep(60000)\n"
        "\tprint(\"never sleep\")\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION selecting(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tDEFER print(\"defer select\")\n"
        "\tSELECT:\n"
        "\t\tCASE IMMUTABLE VALUE value = ch.recv():\n"
        "\t\t\tprint(value.value_or(-1))\n"
        "\t\tEND\n"
        "\t\tCASE AFTER(60000):\n"
        "\t\t\tprint(\"never select\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION selecting\n"
        "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "\tRETURN 7\n"
        "END FUNCTION quick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE a: Task OF void = spawn_task(slow())\n"
        "\tIMMUTABLE VALUE VARIABLE b: Task OF void = spawn_task(selecting(ch))\n"
        "\tdetach_task(a)\n"
        "\tdetach_task(b)\n"
        "\tprint(block_on_task(quick()))\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n",
        "defer sleep\n"
        "defer select\n"
        "7\n"
        "main done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    /* The producer sends after block_on_task returned and the
       spawned receiver was detached; the blocking receive
       still gets the value, and VM finish then clears the
       leftover waiter and its interest. */
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "FROM std IMPORT time\n"
        "PRIVATE ASYNCHRONOUS FUNCTION waiter(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = AWAIT asynchronous::recv OF integer(ch)\n"
        "\tRETURN value.value_or(-1)\n"
        "END FUNCTION waiter\n"
        "PRIVATE ASYNCHRONOUS FUNCTION quick() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "END FUNCTION quick\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE producer: JoinHandle OF boolean = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE ch () RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\ttime::sleep_ms(100)\n"
        "\t\tRETURN ch.send(77)\n"
        "\tEND)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(waiter(ch))\n"
        "\tdetach_task(task)\n"
        "\tblock_on_task(quick())\n"
        "\tprint(\"dropped\")\n"
        "\tIMMUTABLE VALUE VARIABLE value: Maybe OF integer = ch.recv()\n"
        "\tprint(value.value_or(-1))\n"
        "\tMATCH producer.join():\n"
        "\t\tCASE Success(IMMUTABLE VALUE sent):\n"
        "\t\t\tprint(sent)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "dropped\n77\ntrue\n");
}
