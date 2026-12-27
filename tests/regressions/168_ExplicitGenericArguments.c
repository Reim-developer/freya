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
        "import std::typing from std as typing\n"
        "private generic class ServiceClient where T: typing::AnyType:\n"
        "\tprivate field value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic function get(mutable variable self: ServiceClient<T>)"
        " returns T:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable client: ServiceClient<integer> ="
        " new ServiceClient<integer>(value: 42)\n"
        "\tvariable clients: ServiceClient<integer>[] = [client]\n"
        "\tprint(client.get() + len(clients) - 1)\n"
        "end\n",
        "42\n");

    expect_omitted(
        "import std::typing from std as typing\n"
        "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable box: Box = new Box<integer>(value: 1)\n"
        "\tprint(box.value)\n"
        "end\n",
        "generic structure 'Box' requires 1 explicit type "
        "argument(s), found 0");
    expect_omitted(
        "import std::typing from std as typing\n"
        "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private structure Holder:\n"
        "\tpublic field box: Box\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "generic structure 'Box' requires 1 explicit type "
        "argument(s), found 0");
    expect_omitted(
        "private function take(value: Option) returns void:\n"
        "\tprint(1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "generic enumeration 'Option' requires 1 explicit type "
        "argument(s), found 0");
    expect_omitted(
        "private function give() returns Result:\n"
        "\treturn Success(1)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(1)\n"
        "end\n",
        "generic enumeration 'Result' requires 2 explicit type "
        "argument(s), found 0");
    expect_omitted(
        "private function main() returns void:\n"
        "\tvariable items: Map[] = []\n"
        "\tprint(1)\n"
        "end\n",
        "generic type 'Map' requires 2 explicit type "
        "argument(s), found 0");
    expect_omitted(
        "private function main() returns void:\n"
        "\tvariable channel: Channel ="
        " new Channel<integer>(capacity: 1)\n"
        "\tprint(1)\n"
        "end\n",
        "generic type 'Channel' requires 1 explicit type "
        "argument(s), found 0");
}
