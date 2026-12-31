#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: Freya had no scope cleanup construct, so a
   resource acquired in a block was released only on the paths
   the author remembered. defer registers a cleanup expression
   and using binds a resource whose close() runs at block exit;
   both run last-registered first on normal exit, return, break,
   error propagation, panic unwind, and async cancellation. */
static const char *cleanup_source =
    "PRIVATE STRUCTURE Res:\n"
    "\tPUBLIC MUTABLE VALUE FIELD name: string\n"
    "END STRUCTURE Res\n"
    "IMPLEMENT Res:\n"
    "\tPUBLIC FUNCTION close(MUTABLE VALUE SELF: Res) RETURNS IMMUTABLE VALUE void:\n"
    "\t\tprint(\"close \" + SELF.name)\n"
    "\tEND FUNCTION close\n"
    "END IMPLEMENT Res\n"
    "PRIVATE FUNCTION early() RETURNS IMMUTABLE VALUE integer:\n"
    "\tDEFER print(\"defer early\")\n"
    "\tRETURN 7\n"
    "END FUNCTION early\n"
    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    "\tDEFER print(\"defer main 1\")\n"
    "\tDEFER print(\"defer main 2\")\n"
    "\tUSING MUTABLE VALUE r: Res = NEW Res(name: \"a\"):\n"
    "\t\tprint(\"inside\")\n"
    "\tEND\n"
    "\tprint(early())\n"
    "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    "\tWHILE i LESS THAN 3:\n"
    "\t\tDEFER print(\"loop defer\")\n"
    "\t\tBIND i + 1 TO i\n"
    "\t\tIF i EQUAL 2:\n"
    "\t\t\tBREAK\n"
    "\t\tEND\n"
    "\tEND\n"
    "\tprint(\"done\")\n"
    "END FUNCTION main\n";

void test_regression_045_defer_using_cleanup(void) {
    RunResult result = run_source(cleanup_source);
    RunResult jit = run_source_options(cleanup_source, 1, 1);
    const char *expected =
        "inside\n"
        "close a\n"
        "defer early\n"
        "7\n"
        "loop defer\n"
        "loop defer\n"
        "done\n"
        "defer main 2\n"
        "defer main 1\n";
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    /* JIT differential: defer functions run on the interpreter
       with identical output. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, jit.status, jit.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, jit.output);
}

void test_regression_045_defer_runs_on_panic(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE void:\n"
        "\tDEFER print(\"cleanup boom\")\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = 1 / 0\n"
        "\tprint(x)\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tDEFER print(\"cleanup main\")\n"
        "\tboom()\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("cleanup boom\ncleanup main\n",
                             result.output);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "division by zero"));
}

void test_regression_045_defer_runs_on_async_cancel(void) {
    RunResult result = run_source(
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT spawn_task, block_on_task, detach_task\n"
        "PRIVATE ASYNCHRONOUS FUNCTION slow() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tDEFER print(\"cleanup slow\")\n"
        "\tAWAIT asynchronous::sleep(10000)\n"
        "\tRETURN 1\n"
        "END FUNCTION slow\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tDEFER print(\"cleanup run\")\n"
        "\tIMMUTABLE VALUE VARIABLE task: Task OF integer = spawn_task(slow())\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "\tprint(task.cancel())\n"
        "\tdetach_task(task)\n"
        "\tAWAIT asynchronous::sleep(10)\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "\tprint(\"main done\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "true\ncleanup slow\ncleanup run\nmain done\n",
        result.output);
}
