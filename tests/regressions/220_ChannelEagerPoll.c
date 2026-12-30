#include <string.h>

#include "freya/jit.h"
#include "../test_util.h"
#include "unity.h"

/* Regression: a channel transfer that was ready at the
   AWAIT point still suspended the frame, queued the
   primitive, and resumed a scheduler turn later; worse,
   a receiver awaited after an earlier receiver could be
   polled before the earlier waiter was rechecked and
   steal its value, leaving the earlier receiver waiting
   on a value that had already passed it. Scalar channel
   values also allocated a serialized tree node per
   transfer. The case below locks FIFO recipient order,
   lazy future creation, cancellation of a rendezvous
   sender, scalar send/receive and select transfers, and
   closed-channel results, with exact VM/JIT output. On
   the old scheduler the first lines read "c 1" and
   "a 2": the later receiver stole the earlier value. */

void test_regression_220_channel_eager_poll(void) {
    const char *source =
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION receiver(name: string, channel: Channel OF integer) RETURNS Future OF void:\n"
        "\tMATCH AWAIT asynchronous::recv OF integer(channel):\n"
        "\t\tCASE Some(value):\n"
        "\t\t\tprint(\"{name} {value}\")\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"{name} none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION receiver\n"
        "PRIVATE ASYNCHRONOUS FUNCTION sender(channel: Channel OF integer, value: integer) RETURNS Future OF void:\n"
        "\tVARIABLE sent: boolean = AWAIT asynchronous::send OF integer(channel, value)\n"
        "\tprint(\"sent {value} {sent}\")\n"
        "END FUNCTION sender\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS Future OF integer:\n"
        "\tVARIABLE channel: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tVARIABLE a: Task OF void = spawn_task(receiver(\"a\", channel))\n"
        "\tVARIABLE b: Task OF void = spawn_task(sender(channel, 1))\n"
        "\tVARIABLE c: Task OF void = spawn_task(receiver(\"c\", channel))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(channel.send(2))\n"
        "\tAWAIT a\n"
        "\tAWAIT b\n"
        "\tAWAIT c\n"
        "\tVARIABLE lazy: Channel OF integer = NEW Channel OF integer(capacity: 1)\n"
        "\tVARIABLE pending: Future OF boolean = asynchronous::send OF integer(lazy, 9)\n"
        "\tprint(lazy.try_recv().is_some())\n"
        "\tprint(AWAIT pending)\n"
        "\tprint(lazy.try_recv().value_or(-1))\n"
        "\tVARIABLE rendezvous: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
        "\tVARIABLE blocked: Task OF void = spawn_task(sender(rendezvous, 5))\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(blocked.cancel())\n"
        "\tAWAIT asynchronous::yield_now()\n"
        "\tprint(rendezvous.try_recv().is_some())\n"
        "\tVARIABLE bools: Channel OF boolean = NEW Channel OF boolean(capacity: 1)\n"
        "\tVARIABLE floats: Channel OF float = NEW Channel OF float(capacity: 1)\n"
        "\tVARIABLE chars: Channel OF character = NEW Channel OF character(capacity: 1)\n"
        "\tprint(AWAIT asynchronous::send OF boolean(bools, TRUE))\n"
        "\tprint(AWAIT asynchronous::send OF float(floats, 1.5))\n"
        "\tprint(AWAIT asynchronous::send OF character(chars, 'x'))\n"
        "\tprint((AWAIT asynchronous::recv OF boolean(bools)).value_or(FALSE))\n"
        "\tprint((AWAIT asynchronous::recv OF float(floats)).value_or(0.0))\n"
        "\tprint((AWAIT asynchronous::recv OF character(chars)).value_or('?'))\n"
        "\tSELECT:\n"
        "\t\tCASE ok = bools.send(FALSE):\n"
        "\t\t\tprint(ok)\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(\"default\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tSELECT:\n"
        "\t\tCASE value = bools.recv():\n"
        "\t\t\tprint(value.value_or(TRUE))\n"
        "\t\tEND\n"
        "\t\tDEFAULT:\n"
        "\t\t\tprint(\"default\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tbools.close()\n"
        "\tprint(AWAIT asynchronous::send OF boolean(bools, TRUE))\n"
        "\tprint((AWAIT asynchronous::recv OF boolean(bools)).is_some())\n"
        "\tRETURN 4\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n";
    RunResult jit = run_source_options(source, 1, 1);
    RunResult vm = run_source_options(source, 0, 1);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status,
                                  jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(vm.output, jit.output);
    TEST_ASSERT_EQUAL_STRING(vm.diagnostics, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "sent 1 true\n"
        "true\n"
        "a 1\n"
        "c 2\n"
        "false\n"
        "true\n"
        "9\n"
        "true\n"
        "false\n"
        "true\n"
        "true\n"
        "true\n"
        "true\n"
        "1.5\n"
        "x\n"
        "true\n"
        "false\n"
        "false\n"
        "false\n"
        "4\n",
        jit.output);
#if FREYA_JIT_SUPPORTED
    TEST_ASSERT_TRUE_MESSAGE(jit.stats.jit_compiled >= 1,
                             "async program did not compile");
#endif
}
