#include "../test_util.h"
#include "unity.h"

/* Regression: async deadlock detection is unchanged on
   the libuv reactor. A wait cycle with no readiness
   source reports the same diagnostic instead of parking
   forever, and a wait cycle beside an unrelated pending
   timer is not reported early: the pending-io count keeps
   block_on parked until the sleeper finishes, and only
   then does the cycle report. A reactor that parked with
   UV_RUN_DEFAULT or lost the pending-io count would hang
   the first program or fail the second before the sleeper
   prints. */

void test_regression_152_async_deadlock_reactor(void) {
    expect_error_after_output(
        "import std::asynchronous from std as asynchronous\n"
        "private function main() returns void:\n"
        "\tmutable variable tasks: Task<integer>[] = []\n"
        "\tvariable stuck: Function() returns Future<integer> ="
        " asynchronous anonymous function [capture tasks]"
        " () returns Future<integer>:\n"
        "\t\tawait asynchronous::yield_now()\n"
        "\t\treturn await tasks[0]\n"
        "\tend\n"
        "\tvariable task: Task<integer> = spawn(stuck())\n"
        "\ttasks.push(task)\n"
        "\tprint(block_on(task))\n"
        "end\n",
        "\n",
        "asynchronous deadlock: the future waits on a task that can "
        "never run");

    expect_error_after_output(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function sleeper() returns Future<void>:\n"
        "\tawait asynchronous::sleep(30)\n"
        "\tprint(\"sleeper done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable tasks: Task<integer>[] = []\n"
        "\tvariable stuck: Function() returns Future<integer> ="
        " asynchronous anonymous function [capture tasks]"
        " () returns Future<integer>:\n"
        "\t\tawait asynchronous::yield_now()\n"
        "\t\treturn await tasks[0]\n"
        "\tend\n"
        "\tvariable other: Task<void> = spawn(sleeper())\n"
        "\tvariable task: Task<integer> = spawn(stuck())\n"
        "\ttasks.push(task)\n"
        "\tprint(block_on(task))\n"
        "end\n",
        "sleeper done\n\n",
        "asynchronous deadlock: the future waits on a task that can "
        "never run");
}
