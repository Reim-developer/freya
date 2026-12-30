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
        "FROM std IMPORT asynchronous\n"
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT typing\n"
        "PRIVATE ASYNCHRONOUS FUNCTION later() RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\tAWAIT asynchronous::sleep(1)\n"
        "\tRETURN 42\n"
        "END FUNCTION later\n"
        "PRIVATE GENERIC ASYNCHRONOUS FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Future OF T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC MUTABLE VALUE FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "IMPLEMENT Counter:\n"
        "\tPUBLIC ASYNCHRONOUS FUNCTION doubled(IMMUTABLE VALUE SELF: Counter) RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tRETURN SELF.n * 2\n"
        "\tEND FUNCTION doubled\n"
        "END IMPLEMENT Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(block_on_task(later()))\n"
        "\tprint(block_on_task(identity OF string(\"freya\")))\n"
        "\tIMMUTABLE VALUE VARIABLE counter: Counter = NEW Counter(n: 21)\n"
        "\tprint(block_on_task(counter.doubled()))\n"
        "\tIMMUTABLE VALUE VARIABLE run: Function() RETURNS IMMUTABLE VALUE Future OF integer = ASYNCHRONOUS ANONYMOUS FUNCTION () RETURNS IMMUTABLE VALUE Future OF integer:\n"
        "\t\tRETURN 7\n"
        "\tEND\n"
        "\tprint(block_on_task(run()))\n"
        "END FUNCTION main\n",
        "42\nfreya\n42\n7\n");

    {
        RunResult result = run_source(
            "PRIVATE async FUNCTION later() RETURNS IMMUTABLE VALUE Future OF integer:\n"
            "\tRETURN 42\n"
            "END FUNCTION later\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "error["),
            result.diagnostics);
        TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    }
    {
        RunResult result = run_source(
            "FROM std IMPORT async\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
    }
}
