#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: every progressed scheduler turn ended in a
   non-blocking reactor run, an epoll syscall, even when the
   turn was pure channel or spawn work with no pending io:
   the only callback such a run could deliver was the no-op
   async wake, because channel readiness is rechecked
   synchronously each turn. The scheduler now runs the loop
   between turns only when pending io or a finished timer
   awaiting its close callback could deliver a callback.
   The case below locks the run count over a rendezvous
   channel exchange and sequential spawn/await, and that a
   timer racing channel work still fires. */

void test_regression_216_async_nowait_gate(void) {
    const char *source =
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, "
        "block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION producer("
        "IMMUTABLE VALUE channel: Channel OF integer, IMMUTABLE VALUE count: integer) "
        "RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN count:\n"
        "\t\tIMMUTABLE VALUE VARIABLE sent: boolean = AWAIT "
        "asynchronous::send OF integer(channel, i)\n"
        "\t\tIF NOT sent:\n"
        "\t\t\tRETURN\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "END FUNCTION producer\n"
        "PRIVATE ASYNCHRONOUS FUNCTION leaf(IMMUTABLE VALUE value: "
        "integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN value + 1\n"
        "END FUNCTION leaf\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() "
        "RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel OF integer = "
        "NEW Channel OF integer(capacity: 0)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF void = "
        "spawn_task(producer(channel, 200))\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tMATCH AWAIT asynchronous::recv OF "
        "integer(channel):\n"
        "\t\t\tCASE Some(IMMUTABLE VALUE value):\n"
        "\t\t\t\tBIND total + value TO total\n"
        "\t\t\tEND\n"
        "\t\t\tCASE None:\n"
        "\t\t\t\tdetach_task(task)\n"
        "\t\t\t\tRETURN -1\n"
        "\t\t\tEND\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tAWAIT task\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 200:\n"
        "\t\tIMMUTABLE VALUE VARIABLE spawned: Task OF integer = "
        "spawn_task(leaf(i))\n"
        "\t\tBIND total + AWAIT spawned TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tRETURN total\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    /* 19900 from the channel, 20100 from the leaves. */
    TEST_ASSERT_EQUAL_STRING("40000\n", jit.output);
    /* The sleep at the end is the only pending io, so the
       non-blocking runs stay a small constant (the timer
       close drain at block_on_task exit included) instead
       of growing with the 400 channel and spawn turns. */
    TEST_ASSERT_TRUE_MESSAGE(
        jit.stats.reactor_nowait_runs <= 4,
        "channel and spawn turns ran the reactor");
    TEST_ASSERT_TRUE_MESSAGE(
        vm.stats.reactor_nowait_runs <= 4,
        "channel and spawn turns ran the reactor");
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "async program did not compile");
#endif
}
