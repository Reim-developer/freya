#include "unity.h"
#include "../test_util.h"

/* Regression: CALL_STD for async::recv and
   fs::read_async looked the result enum up by the bare
   name "Option"/"Result", but the declaration carries the
   monomorphized instantiation name, so the enum index was the
   0xFFFF sentinel and completing the future read out of
   bounds. The index comes from the Future element type. */
void test_regression_027_async_recv_enum_index(void) {
    RunResult result = run_source(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function produce(ch: Channel<integer>) returns "
        "Future<void>:\n"
        "\tawait asynchronous::sleep(1)\n"
        "\tch.send(7)\n"
        "\tch.close()\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable ch: Channel<integer> = new Channel<integer>(capacity: unbounded)\n"
        "\tvariable task: Task<void> = spawn(produce(ch))\n"
        "\tmatch await asynchronous::recv<integer>(ch):\n"
        "\t\tcase Some(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tawait task\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7\n", result.output);
}
