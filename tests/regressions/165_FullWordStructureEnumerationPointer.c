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
        "FROM std IMPORT ffi\n"
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE GENERIC ENUMERATION Choice WHERE T: typing::AnyType:\n"
        "\tSome(T)\n"
        "\tNone\n"
        "END ENUMERATION Choice\n"
        "PRIVATE FUNCTION classify(IMMUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE string:\n"
        "\tIF n LESS THAN 0:\n"
        "\t\tRETURN \"negative\"\n"
        "\tELSE IF n EQUAL 0:\n"
        "\t\tRETURN \"zero\"\n"
        "\tELSE:\n"
        "\t\tRETURN \"positive\"\n"
        "\tEND\n"
        "END FUNCTION classify\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF integer = NEW Box OF integer(value: 41)\n"
        "\tIMMUTABLE VALUE VARIABLE choice: Choice OF integer = Choice::Some(1)\n"
        "\tprint(box.value + 1)\n"
        "\tprint(classify(0))\n"
        "\tIMMUTABLE VALUE VARIABLE p: pointer = UNSAFE ffi::alloc(16)\n"
        "\tUNSAFE ffi::write_byte(UNSAFE ffi::pointer_add(p, 8), 7)\n"
        "\tprint(UNSAFE ffi::read_byte(UNSAFE ffi::pointer_add(p, 8)))\n"
        "\tUNSAFE ffi::free(p)\n"
        "\tMATCH choice:\n"
        "\t\tCASE Choice::Some(IMMUTABLE VALUE value) THEN print(value)\n"
        "\t\tCASE Choice::None THEN print(0)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "42\nzero\n7\n1\n");

    expect_rejected_plain(
        "PRIVATE struct Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END\n");
    expect_rejected_plain(
        "PRIVATE enum Shape:\n"
        "\tCircle(float)\n"
        "END\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE:\n"
        "\t\tprint(1)\n"
        "\telif FALSE:\n"
        "\t\tprint(2)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: ptr = 0\n"
        "END FUNCTION main\n");
}
