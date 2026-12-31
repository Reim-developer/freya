#include "../test_util.h"
#include "unity.h"

/* Regression: async deadlock detection is unchanged on
   the libuv reactor. A wait cycle with no readiness
   source reports the same diagnostic instead of parking
   forever, and a wait cycle beside an unrelated pending
   timer is not reported early: the pending-io count keeps
   block_on_task parked until the sleeper finishes, and only
   then does the cycle report. A reactor that parked with
   UV_RUN_DEFAULT or lost the pending-io count would hang
   the first program or fail the second before the sleeper
   prints. */

void test_regression_152_async_deadlock_reactor(void) {
    expect_error_after_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION drain(IMMUTABLE VALUE tasks: ARRAY OF (Task OF integer)) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE task: Task OF integer IN tasks:\n"
        "\t\tBIND total + AWAIT task TO total\n"
        "\t  END\n"
        "\tRETURN total\n"
        "END FUNCTION drain\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF integer) = ARRAY END\n"
        "\tIMMUTABLE VALUE VARIABLE stuck: Function() RETURNS IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE tasks () RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tRETURN AWAIT drain(tasks)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(stuck())\n"
        "\ttasks.push(task)\n"
        "\tprint(block_on_task(tasks AT 0))\n"
        "END FUNCTION main\n",
        "",
        "asynchronous deadlock: the future waits on a task that can "
        "never run");

    expect_error_after_output(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION sleeper() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tAWAIT asynchronous::sleep(30)\n"
        "\tprint(\"sleeper done\")\n"
        "END FUNCTION sleeper\n"
        "PRIVATE ASYNCHRONOUS FUNCTION drain(IMMUTABLE VALUE tasks: ARRAY OF (Task OF integer)) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE task: Task OF integer IN tasks:\n"
        "\t\tBIND total + AWAIT task TO total\n"
        "\t  END\n"
        "\tRETURN total\n"
        "END FUNCTION drain\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE tasks: ARRAY OF (Task OF integer) = ARRAY END\n"
        "\tIMMUTABLE VALUE VARIABLE stuck: Function() RETURNS IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION CAPTURE MUTABLE VALUE tasks () RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tAWAIT asynchronous::yield_now()\n"
        "\t\tRETURN AWAIT drain(tasks)\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE other: Task OF void = spawn_task(sleeper())\n"
        "\tdetach_task(other)\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(stuck())\n"
        "\ttasks.push(task)\n"
        "\tprint(block_on_task(tasks AT 0))\n"
        "END FUNCTION main\n",
        "sleeper done\n",
        "asynchronous deadlock: the future waits on a task that can "
        "never run");
}
