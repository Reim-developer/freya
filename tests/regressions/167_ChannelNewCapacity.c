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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE un: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tun.send(1)\n"
        "\tun.send(2)\n"
        "\tprint(un.recv().value_or(0) + un.recv().value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE bounded: Channel OF integer = NEW Channel OF integer(capacity: 16)\n"
        "\tbounded.send(3)\n"
        "\tprint(bounded.recv().value_or(0))\n"
        "\tIMMUTABLE VALUE VARIABLE rendezvous: Channel OF integer = NEW Channel OF integer(capacity: 0)\n"
        "\tprint(rendezvous.try_recv().is_some())\n"
        "END FUNCTION main\n",
        "3\n3\nfalse\n");

    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer()\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(16)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = Channel OF integer::unbounded()\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
}
