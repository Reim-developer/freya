#include "unity.h"
#include "../test_util.h"

/* Regression: a channel is constructed only with new and an
   explicit named capacity: unbounded, 0 for rendezvous, or a
   positive bound. There is no default capacity and no static
   factory form. On the previous surface the accepted program
   did not parse and the factory form ran. */

static void expect_rejected_plain(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, "error["),
                                 result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_167_channel_new_capacity(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable un: Channel<integer> ="
        " new Channel<integer>(capacity: unbounded)\n"
        "\tun.send(1)\n"
        "\tun.send(2)\n"
        "\tprint(un.recv().value_or(0) + un.recv().value_or(0))\n"
        "\tvariable bounded: Channel<integer> ="
        " new Channel<integer>(capacity: 16)\n"
        "\tbounded.send(3)\n"
        "\tprint(bounded.recv().value_or(0))\n"
        "\tvariable rendezvous: Channel<integer> ="
        " new Channel<integer>(capacity: 0)\n"
        "\tprint(rendezvous.try_recv().is_some())\n"
        "end\n",
        "3\n3\nfalse\n");

    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>()\n"
        "\tprint(1)\n"
        "end\n");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(16)\n"
        "\tprint(1)\n"
        "end\n");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> ="
        " Channel<integer>::unbounded()\n"
        "\tprint(1)\n"
        "end\n");
}
