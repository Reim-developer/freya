#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: scheduling and driving a task are explicit
   imports, not plain builtins. std::asynchronous exports
   spawn_task and block_on_task, imported with
   FROM std::asynchronous IMPORT spawn_task, block_on_task,
   renamed with AS when a bound name collides, or reached
   through the whole module after FROM std IMPORT
   asynchronous. The old bare spawn and block_on names, and
   the new names without an import, are plain errors with no
   migration hint. Semantics are unchanged: a spawned task
   runs only while block_on_task drives the loop, results and
   errors propagate at the await or drive point, cancellation
   is cooperative, block_on_task accepts a Future OF T or a
   Task OF T for any T, and block_on_task inside an
   asynchronous function is still rejected under every
   spelling. */

static void expect_plain_unknown(const char *source,
                                 const char *forbidden) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["),
        result.diagnostics);
    /* Plain error: the diagnostic must not name the new form
       as a rewrite of the old one. */
    TEST_ASSERT_NULL_MESSAGE(
        strstr(result.diagnostics, forbidden),
        result.diagnostics);
    TEST_ASSERT_NULL_MESSAGE(
        strstr(result.diagnostics, "FROM std::asynchronous"),
        result.diagnostics);
    TEST_ASSERT_NULL_MESSAGE(
        strstr(result.diagnostics, "was removed"),
        result.diagnostics);
}

void test_regression_201_spawn_task_import(void) {
    /* Imported names drive a real task end to end: the task
       sleeps, yields, and its result reaches the driver. */
    expect_output(
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, sleep, yield_now\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT sleep(1)\n"
        "\tAWAIT yield_now()\n"
        "\tRETURN x * 2\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION both() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(fetch(100))\n"
        "\tIMMUTABLE VALUE VARIABLE a: integer = AWAIT fetch(21)\n"
        "\tIMMUTABLE VALUE VARIABLE b: integer = AWAIT task\n"
        "\tRETURN a + b\n"
        "END FUNCTION both\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(both()))\n"
        "END FUNCTION main\n",
        "242\n");
    /* block_on_task accepts a Task directly and any element
       type, including string and void. */
    expect_output(
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, yield_now\n"
        "PRIVATE ASYNCHRONOUS FUNCTION word() RETURNS IMMUTABLE VALUE Future OF string:\n"
        "\tAWAIT yield_now()\n"
        "\tRETURN \"freya\"\n"
        "END FUNCTION word\n"
        "PRIVATE ASYNCHRONOUS FUNCTION quiet() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tAWAIT yield_now()\n"
        "END FUNCTION quiet\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF string = spawn_task(word())\n"
        "\tprint(block_on_task(task))\n"
        "\tblock_on_task(quiet())\n"
        "\tprint(\"done\")\n"
        "END FUNCTION main\n",
        "freya\ndone\n");
    /* Whole-module access keeps working. */
    expect_output(
        "FROM std IMPORT asynchronous\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tRETURN x + 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = asynchronous::spawn_task(fetch(41))\n"
        "\tRETURN AWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(asynchronous::block_on_task(run()))\n"
        "END FUNCTION main\n",
        "42\n");
    /* AS renames both imports around colliding declarations;
       the local names keep their own meaning. */
    expect_output(
        "FROM std::asynchronous IMPORT spawn_task AS launch, block_on_task AS drive, yield_now\n"
        "PRIVATE FUNCTION spawn_task(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION spawn_task\n"
        "PRIVATE FUNCTION block_on_task(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x + 2\n"
        "END FUNCTION block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT yield_now()\n"
        "\tRETURN x * 3\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = launch(fetch(14))\n"
        "\tRETURN AWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(spawn_task(1))\n"
        "\tprint(block_on_task(1))\n"
        "\tprint(drive(run()))\n"
        "END FUNCTION main\n",
        "2\n3\n42\n");
    /* Cancellation is unchanged through the imported names. */
    expect_output(
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task, sleep\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT sleep(10000)\n"
        "\tRETURN 1\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(slow())\n"
        "\tprint(task.cancel())\n"
        "\tprint(task.cancel())\n"
        "\tdetach_task(task)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "true\nfalse\n");
    expect_error(
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, sleep\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT sleep(10000)\n"
        "\tRETURN 1\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(slow())\n"
        "\ttask.cancel()\n"
        "\tRETURN AWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "task cancelled");
    /* Errors inside a spawned task re-raise at the drive
       point. */
    expect_error(
        "FROM std::asynchronous IMPORT block_on_task, yield_now\n"
        "PRIVATE ASYNCHRONOUS FUNCTION boom() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT yield_now()\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY 1 END\n"
        "\tRETURN xs AT 5\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(boom()))\n"
        "END FUNCTION main\n",
        "out of bounds");
    /* The old bare names are plain errors, import or not. */
    expect_plain_unknown(
        "FROM std IMPORT asynchronous\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn(fetch())\n"
        "\tRETURN AWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(asynchronous::block_on_task(run()))\n"
        "END FUNCTION main\n",
        "spawn_task");
    expect_plain_unknown(
        "FROM std::asynchronous IMPORT spawn_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on(fetch()))\n"
        "END FUNCTION main\n",
        "block_on_task");
    /* The new names are not implicit either. */
    expect_plain_unknown(
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(fetch()))\n"
        "END FUNCTION main\n",
        "FROM std");
    expect_plain_unknown(
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(fetch())\n"
        "\tRETURN AWAIT task\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(run())\n"
        "END FUNCTION main\n",
        "FROM std");
    /* Type errors keep their shape under the new names. */
    expect_error(
        "FROM std::asynchronous IMPORT spawn_task\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(1)\n"
        "\tprint(task.is_done())\n"
        "END FUNCTION main\n",
        "spawn_task");
    expect_error(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(1))\n"
        "END FUNCTION main\n",
        "block_on_task");
    /* Driving the loop from inside an asynchronous function
       is rejected under the imported, aliased, and
       whole-module spellings alike. */
    expect_error(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN block_on_task(fetch())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "block_on_task");
    expect_error(
        "FROM std::asynchronous IMPORT block_on_task AS drive\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN drive(fetch())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(drive(run()))\n"
        "END FUNCTION main\n",
        "block_on_task");
    expect_error(
        "FROM std IMPORT asynchronous\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN asynchronous::block_on_task(fetch())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(asynchronous::block_on_task(run()))\n"
        "END FUNCTION main\n",
        "block_on_task");
    expect_error(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN block_on_task OF integer(fetch())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "block_on_task");
    /* The hidden primitives stay hidden under their own
       names too. */
    expect_error(
        "PRIVATE ASYNCHRONOUS FUNCTION fetch() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION fetch\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(builtin::asynchronous_block_on_task(fetch()))\n"
        "END FUNCTION main\n",
        "not part of the public surface");
}
