#include "unity.h"
#include "../test_util.h"

/* Regression: joining a JoinHandle<void> demanded a copy of
   the void Success payload. Hippo's per-connection thread is the
   natural shape: a void worker, joined for its completion.
   The Success payload is the unit value and needs no copy. The
   string prefix/suffix methods Hippo's request parser uses
   are exercised on the same path. */
void test_regression_104_join_handle_void(void) {
    const char *source =
        "private function work(n: integer) returns void:\n"
        "\tprint(n)\n"
        "\tprint(\"hippo\".starts_with(\"hip\"))\n"
        "\tprint(\"hippo\".starts_with(\"ppo\"))\n"
        "\tprint(\"hippo\".ends_with(\"ppo\"))\n"
        "\tprint(\"hippo\".ends_with(\"hip\"))\n"
        "\tprint(\"hippo\".starts_with(\"\"))\n"
        "\tprint(\"hi\".ends_with(\"hippo\"))\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable n: integer = 42\n"
        "\tvariable handle: JoinHandle<void> = thread_spawn("
        "anonymous function [capture n]() returns void:\n"
        "\t\twork(n)\n"
        "\tend)\n"
        "\tmatch handle.join():\n"
        "\t\tcase Success(done):\n"
        "\t\t\tprint(\"joined\")\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n";
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "42\ntrue\nfalse\ntrue\nfalse\ntrue\nfalse\njoined\n",
        result.output);
    TEST_ASSERT_EQUAL_STRING("", result.diagnostics);
}
