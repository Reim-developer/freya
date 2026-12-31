#include "unity.h"
#include "../test_util.h"

/* Regression: every type annotation involving generics
   carries the full explicit type arguments, in variable,
   field, parameter, return, and collection element
   positions, including the self type inside a generic class
   and the builtin generic types. An omitted argument list
   is an error naming the type and the expected count. */

static void expect_omitted(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
}

void test_regression_168_explicit_generic_arguments(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC CLASS ServiceClient WHERE T: typing::AnyType:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: T):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION get(MUTABLE VALUE SELF: ServiceClient OF T) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS ServiceClient\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE client: ServiceClient OF integer = NEW ServiceClient OF integer(value: 42)\n"
        "\tIMMUTABLE VALUE VARIABLE clients: ARRAY OF (ServiceClient OF integer) = ARRAY client END\n"
        "\tprint(client.get() + len(clients) - 1)\n"
        "END FUNCTION main\n",
        "42\n");

    expect_omitted(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box = NEW Box OF integer(value: 1)\n"
        "\tprint(box.value)\n"
        "END FUNCTION main\n",
        "generic structure 'Box' requires 1 explicit type argument(s), found 0");
    expect_omitted(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE STRUCTURE Holder:\n"
        "\tPUBLIC MUTABLE VALUE FIELD box: Box\n"
        "END STRUCTURE Holder\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "generic structure 'Box' requires 1 explicit type argument(s), found 0");
    expect_omitted(
        "PRIVATE FUNCTION take(IMMUTABLE VALUE value: Maybe) RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION take\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "generic enumeration 'Maybe' requires 1 explicit type argument(s), found 0");
    expect_omitted(
        "PRIVATE FUNCTION give() RETURNS IMMUTABLE VALUE Result:\n"
        "\tRETURN Success(1)\n"
        "END FUNCTION give\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "generic enumeration 'Result' requires 2 explicit type argument(s), found 0");
    expect_omitted(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE items: ARRAY OF Map = ARRAY END\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "generic type 'Map' requires 2 explicit type argument(s), found 0");
    expect_omitted(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE channel: Channel = NEW Channel OF integer(capacity: 1)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "generic type 'Channel' requires 1 explicit type argument(s), found 0");
}
