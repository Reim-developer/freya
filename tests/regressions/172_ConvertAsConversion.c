#include "unity.h"
#include "../test_util.h"

/* Regression: conversion is the AS form. Primitive
   conversions are numeric to numeric and integer to
   character and back, range-checked at runtime. A custom
   conversion is IMPLEMENT typing::Convert OF Target FOR
   Source with a convert method, and source AS Target runs
   it. Unrelated types are a compile error naming both
   types, a same-type AS is redundant and rejected, and the
   old conversion calls float(x) and integer(x) are plain
   errors with no migration hint. BIND source AS Target TO
   target states a conversion into a differently typed
   target; a same-type BIND writes no AS. */

static void expect_convert_rejected(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_172_convert_as_conversion(void) {
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE STRUCTURE Celsius:\n"
        "\tPUBLIC MUTABLE VALUE FIELD degrees: float\n"
        "END STRUCTURE Celsius\n"
        "PRIVATE STRUCTURE Fahrenheit:\n"
        "\tPUBLIC MUTABLE VALUE FIELD degrees: float\n"
        "END STRUCTURE Fahrenheit\n"
        "IMPLEMENT typing::Convert OF Fahrenheit FOR Celsius:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
        "RETURNS IMMUTABLE VALUE Fahrenheit:\n"
        "\t\tRETURN NEW Fahrenheit(degrees: "
        "SELF.degrees * 1.8 + 32.0)\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Celsius\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE ratio: float = 0.0\n"
        "\tBIND 1 + 2 AS float TO ratio\n"
        "\tprint(ratio)\n"
        "\tprint(2.9 AS integer)\n"
        "\tprint('a' AS integer)\n"
        "\tprint(98 AS character)\n"
        "\tIMMUTABLE VALUE VARIABLE boiling: Celsius = "
        "NEW Celsius(degrees: 100.0)\n"
        "\tIMMUTABLE VALUE VARIABLE converted: Fahrenheit = "
        "boiling AS Fahrenheit\n"
        "\tprint(converted.degrees)\n"
        "\tMUTABLE VALUE VARIABLE count: integer = 0\n"
        "\tBIND 7 TO count\n"
        "\tprint(count)\n"
        "END FUNCTION main\n",
        "3\n2\n97\nb\n212\n7\n");
    /* Range-checked: out of range is a runtime error. */
    expect_convert_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(3000000000 AS i32)\n"
        "END FUNCTION main\n");
    /* Unrelated custom types name both types. */
    {
        RunResult result = run_source(
            "PRIVATE STRUCTURE Left:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Left\n"
            "PRIVATE STRUCTURE Right:\n"
            "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
            "END STRUCTURE Right\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE left: Left = NEW Left(value: 1)\n"
            "\tprint(left AS Right)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "no conversion from Left"),
            result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "to Right"),
            result.diagnostics);
    }
    /* Same-type AS is redundant. */
    expect_convert_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE count: integer = 1\n"
        "\tprint(count AS integer)\n"
        "END FUNCTION main\n");
    /* Old conversion calls are plain errors. */
    expect_convert_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(float(1))\n"
        "END FUNCTION main\n");
    expect_convert_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(integer(2.5))\n"
        "END FUNCTION main\n");
    expect_convert_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(character(98))\n"
        "END FUNCTION main\n");
}
