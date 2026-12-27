#include "unity.h"
#include "../test_util.h"

/* Regression: the asynchronous keyword is spelled in full.
   Asynchronous functions, generic asynchronous functions,
   asynchronous methods, and asynchronous anonymous functions
   are accepted, the std/asynchronous module provides the
   event-loop helpers, and the async spelling is a plain
   error with no migration hint. On the previous surface the
   accepted program did not parse. */

void test_regression_162_asynchronous_keyword(void) {
    expect_output(
        "import std::asynchronous from std as asynchronous\n"
        "import std::typing from std as typing\n"
        "private asynchronous function later() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(1)\n"
        "\treturn 42\n"
        "end\n"
        "private generic asynchronous function identity(value: T)"
        " where T: typing::AnyType returns Future<T>:\n"
        "\treturn value\n"
        "end\n"
        "private structure Counter:\n"
        "\tpublic field n: integer\n"
        "end\n"
        "implement Counter:\n"
        "\tpublic asynchronous function doubled(self: Counter)"
        " returns Future<integer>:\n"
        "\t\treturn self.n * 2\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(later()))\n"
        "\tprint(block_on(identity<string>(\"freya\")))\n"
        "\tvariable counter: Counter = new Counter(n: 21)\n"
        "\tprint(block_on(counter.doubled()))\n"
        "\tvariable run: Function() returns Future<integer> ="
        " asynchronous anonymous function () returns Future<integer>:\n"
        "\t\treturn 7\n"
        "\tend\n"
        "\tprint(block_on(run()))\n"
        "end\n",
        "42\nfreya\n42\n7\n");

    {
        RunResult result = run_source(
            "private async function later() returns Future<integer>:\n"
            "\treturn 42\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "error["),
            result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
    {
        RunResult result = run_source(
            "import std::async from std as async\n"
            "private function main() returns void:\n"
            "\tprint(1)\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
    }
}
