#include "unity.h"
#include "../test_util.h"

/* Regression: CALL_STD for async::recv and
   fs::read_async looked the result enum up by the bare
   name "Maybe"/"Result", but the declaration carries the
   monomorphized instantiation name, so the enum index was the
   0xFFFF sentinel and completing the future read out of
   bounds. The index comes from the Future element type. */
void test_regression_027_async_recv_enum_index(void) {
    RunResult result = run_source(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION produce(IMMUTABLE VALUE ch: Channel OF integer) RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tch.send(7)\n"
        "\tch.close()\n"
        "END FUNCTION produce\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE ch: Channel OF integer = NEW Channel OF integer(capacity: unbounded)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF void = spawn_task(produce(ch))\n"
        "\tMATCH AWAIT asynchronous::recv OF integer(ch):\n"
        "\t\tCASE Some(IMMUTABLE VALUE v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE None:\n"
        "\t\t\tprint(\"none\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tAWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("7\n", result.output);
}
