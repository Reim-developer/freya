#include "unity.h"
#include "../test_util.h"

/* Regression: structure, enumeration, else if, and pointer
   are spelled in full, and ffi::pointer_add replaces the
   abbreviated name. The struct, enum, elif, and ptr spellings
   are plain errors with no migration hint. On the previous
   surface the accepted program did not parse. */

static void expect_rejected_plain(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, "error["),
                                 result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_165_full_word_structure_enumeration_pointer(void) {
    expect_output(
        "import std::ffi from std as ffi\n"
        "import std::typing from std as typing\n"
        "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private generic enumeration Maybe where T: typing::AnyType:\n"
        "\tSome(T)\n"
        "\tNone\n"
        "end\n"
        "private function classify(n: integer) returns string:\n"
        "\tif n < 0:\n"
        "\t\treturn \"negative\"\n"
        "\telse if n == 0:\n"
        "\t\treturn \"zero\"\n"
        "\telse:\n"
        "\t\treturn \"positive\"\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable box: Box<integer> = new Box<integer>(value: 41)\n"
        "\tvariable maybe: Maybe<integer> = Maybe::Some(1)\n"
        "\tprint(box.value + 1)\n"
        "\tprint(classify(0))\n"
        "\tvariable p: pointer = unsafe ffi::alloc(16)\n"
        "\tunsafe ffi::write_byte(unsafe ffi::pointer_add(p, 8), 7)\n"
        "\tprint(unsafe ffi::read_byte(unsafe ffi::pointer_add(p, 8)))\n"
        "\tunsafe ffi::free(p)\n"
        "\tmatch maybe:\n"
        "\t\tcase Maybe::Some(value) => print(value)\n"
        "\t\tcase Maybe::None => print(0)\n"
        "\tend\n"
        "end\n",
        "42\nzero\n7\n1\n");

    expect_rejected_plain(
        "private struct Point:\n"
        "\tpublic field x: integer\n"
        "end\n");
    expect_rejected_plain(
        "private enum Shape:\n"
        "\tCircle(float)\n"
        "end\n");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tif true:\n"
        "\t\tprint(1)\n"
        "\telif false:\n"
        "\t\tprint(2)\n"
        "\tend\n"
        "end\n");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable p: ptr = 0\n"
        "end\n");
}
