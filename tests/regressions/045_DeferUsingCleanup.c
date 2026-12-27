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
    "private structure Res:\n"
    "\tpublic field name: string\n"
    "end\n"
    "implement Res:\n"
    "\tpublic function close(mutable variable self: Res) returns void:\n"
    "\t\tprint(\"close \" + self.name)\n"
    "\tend\n"
    "end\n"
    "private function early() returns integer:\n"
    "\tdefer print(\"defer early\")\n"
    "\treturn 7\n"
    "end\n"
    "private function main() returns void:\n"
    "\tdefer print(\"defer main 1\")\n"
    "\tdefer print(\"defer main 2\")\n"
    "\tusing r: Res = new Res(name: \"a\"):\n"
    "\t\tprint(\"inside\")\n"
    "\tend\n"
    "\tprint(early())\n"
    "\tmutable variable i: integer = 0\n"
    "\twhile i < 3:\n"
    "\t\tdefer print(\"loop defer\")\n"
    "\t\ti = i + 1\n"
    "\t\tif i == 2:\n"
    "\t\t\tbreak\n"
    "\t\tend\n"
    "\tend\n"
    "\tprint(\"done\")\n"
    "end\n";

void test_regression_045_defer_using_cleanup(void) {
    RunResult result = run_source(cleanup_source);
    RunResult jit = run_source_options(cleanup_source, 1, 1);
    const char *expected =
        "inside\nclose a\ndefer early\n7\nloop defer\n"
        "loop defer\ndone\ndefer main 2\ndefer main 1\n";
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
        "private function boom() returns void:\n"
        "\tdefer print(\"cleanup boom\")\n"
        "\tvariable x: integer = 1 / 0\n"
        "\tprint(x)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tdefer print(\"cleanup main\")\n"
        "\tboom()\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("cleanup boom\ncleanup main\n",
                             result.output);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "division by zero"));
}

void test_regression_045_defer_runs_on_async_cancel(void) {
    RunResult result = run_source(
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function slow() returns Future<integer>:\n"
        "\tdefer print(\"cleanup slow\")\n"
        "\tawait asynchronous::sleep(10000)\n"
        "\treturn 1\n"
        "end\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tdefer print(\"cleanup run\")\n"
        "\tvariable task: Task<integer> = spawn(slow())\n"
        "\tawait asynchronous::sleep(10)\n"
        "\tprint(task.cancel())\n"
        "\tawait asynchronous::sleep(10)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "\tprint(\"main done\")\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "true\ncleanup slow\ncleanup run\nmain done\n",
        result.output);
}
