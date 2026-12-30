#include "unity.h"
#include "../test_util.h"

/* Regression: core methods appended after the collection range
   (Task/Future/Channel/JoinHandle) were routed to the
   collection handler by a >= comparison, returning void where
   a Maybe payload was expected. Channel send/recv and task
   cancel must reach their own handlers. */
void test_regression_024_core_method_routing(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tprint(ch.send(7))\n"
        "\tMATCH ch.recv():\n"
        "\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(ch.is_closed())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n7\nfalse\n", result.output);
}
