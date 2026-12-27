#include "unity.h"
#include "../test_util.h"

/* Regression: core methods appended after the collection range
   (Task/Future/Channel/JoinHandle) were routed to the
   collection handler by a >= comparison, returning void where
   an Option payload was expected. Channel send/recv and task
   cancel must reach their own handlers. */
void test_regression_024_core_method_routing(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tprint(ch.send(7))\n"
        "\tmatch ch.recv():\n"
        "\t\tcase Some(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(ch.is_closed())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n7\nfalse\n", result.output);
}
