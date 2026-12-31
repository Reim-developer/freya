#include "unity.h"
#include "../test_util.h"

/* Regression: one type implements Convert for two different
   targets and AS selects the implement by its written target.
   The selection holds for a concrete receiver, a generic
   receiver, a parameter bounded by Convert for each target
   (including both bounds at once), a dynamic Convert value
   for each target, and a trait with Convert supertraits for
   both targets. A second implement for the same target, an
   overlapping generic implement, an unqualified convert()
   call, and a local Convert trait claiming the same target
   as typing::Convert are plain errors. On the previous
   surface the second implement was a duplicate-implement
   error and the second target had no conversion. */

static void expect_convert_error(const char *source,
                                 const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

#define CELSIUS_HEAD                                               \
    "FROM std IMPORT typing\n"                      \
    "PRIVATE STRUCTURE Celsius:\n"                                 \
    "\tPUBLIC MUTABLE VALUE FIELD degrees: float\n"                              \
    "END STRUCTURE Celsius\n"                                      \
    "PRIVATE STRUCTURE Fahrenheit:\n"                              \
    "\tPUBLIC MUTABLE VALUE FIELD degrees: float\n"                              \
    "END STRUCTURE Fahrenheit\n"                                   \
    "IMPLEMENT typing::Convert OF Fahrenheit FOR Celsius:\n"        \
    "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "                    \
    "RETURNS IMMUTABLE VALUE Fahrenheit:\n"                                        \
    "\t\tRETURN NEW Fahrenheit(degrees: "                          \
    "SELF.degrees * 1.8 + 32.0)\n"                                 \
    "\tEND FUNCTION convert\n"                                     \
    "END IMPLEMENT Celsius\n"                                      \
    "IMPLEMENT typing::Convert OF string FOR Celsius:\n"            \
    "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) RETURNS IMMUTABLE VALUE string:\n"    \
    "\t\tRETURN \"celsius\"\n"                                      \
    "\tEND FUNCTION convert\n"                                     \
    "END IMPLEMENT Celsius\n"

void test_regression_180_convert_two_targets(void) {
    /* Concrete receiver, both bounds at once, and a dynamic
       value for each target. */
    expect_output(
        CELSIUS_HEAD
        "PRIVATE GENERIC FUNCTION both(IMMUTABLE VALUE value: T) WHERE T: "
        "(typing::Convert OF Fahrenheit) AND "
        "(typing::Convert OF string) RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN value AS string\n"
        "END FUNCTION both\n"
        "PRIVATE GENERIC FUNCTION via_dynamic(IMMUTABLE VALUE value: T) WHERE "
        "T: typing::Convert OF string RETURNS IMMUTABLE VALUE string:\n"
        "\tIMMUTABLE VALUE VARIABLE dynamic_value: "
        "SHARED DYNAMIC typing::Convert OF string = value AS SHARED DYNAMIC typing::Convert OF string\n"
        "\tRETURN dynamic_value AS string\n"
        "END FUNCTION via_dynamic\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE boiling: Celsius = "
        "NEW Celsius(degrees: 100.0)\n"
        "\tprint((boiling AS Fahrenheit).degrees)\n"
        "\tprint(boiling AS string)\n"
        "\tprint(both OF Celsius(boiling))\n"
        "\tprint(via_dynamic OF Celsius(boiling))\n"
        "\tIMMUTABLE VALUE VARIABLE dynamic_f: "
        "SHARED DYNAMIC typing::Convert OF Fahrenheit = boiling AS SHARED DYNAMIC typing::Convert OF Fahrenheit\n"
        "\tprint((dynamic_f AS Fahrenheit).degrees)\n"
        "\tIMMUTABLE VALUE VARIABLE dynamic_s: "
        "SHARED DYNAMIC typing::Convert OF string = boiling AS SHARED DYNAMIC typing::Convert OF string\n"
        "\tprint(dynamic_s AS string)\n"
        "END FUNCTION main\n",
        "212\ncelsius\ncelsius\ncelsius\n212\ncelsius\n");

    /* Generic receiver with a Convert implement per target. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT typing::Convert OF integer FOR "
        "Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "GENERIC IMPLEMENT typing::Convert OF string FOR "
        "Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"boxed\"\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE box: Box OF float = "
        "NEW Box OF float(value: 2.5)\n"
        "\tprint(box AS integer)\n"
        "\tprint(box AS string)\n"
        "\tIMMUTABLE VALUE VARIABLE dynamic_box: "
        "SHARED DYNAMIC typing::Convert OF string = box AS SHARED DYNAMIC typing::Convert OF string\n"
        "\tprint(dynamic_box AS string)\n"
        "END FUNCTION main\n",
        "1\nboxed\nboxed\n");

    /* A trait with Convert supertraits for both targets: the
       bound and the dynamic vtable each select by target. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Both: typing::Convert OF integer + "
        "typing::Convert OF string:\n"
        "END TRAIT Both\n"
        "PRIVATE STRUCTURE Celsius:\n"
        "\tPUBLIC MUTABLE VALUE FIELD degrees: float\n"
        "END STRUCTURE Celsius\n"
        "IMPLEMENT typing::Convert OF integer FOR Celsius:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 100\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Celsius\n"
        "IMPLEMENT typing::Convert OF string FOR Celsius:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"celsius\"\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Celsius\n"
        "IMPLEMENT Both FOR Celsius:\n"
        "END IMPLEMENT Celsius\n"
        "PRIVATE GENERIC FUNCTION via_both(IMMUTABLE VALUE value: T) WHERE "
        "T: Both RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN value AS string\n"
        "END FUNCTION via_both\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE boiling: Celsius = "
        "NEW Celsius(degrees: 100.0)\n"
        "\tprint(via_both OF Celsius(boiling))\n"
        "\tIMMUTABLE VALUE VARIABLE dynamic_both: SHARED DYNAMIC Both = boiling AS SHARED DYNAMIC Both\n"
        "\tprint(dynamic_both AS integer)\n"
        "\tprint(dynamic_both AS string)\n"
        "END FUNCTION main\n",
        "celsius\n100\ncelsius\n");

    /* The same target twice is a duplicate implement. */
    expect_convert_error(
        CELSIUS_HEAD
        "IMPLEMENT typing::Convert OF string FOR Celsius:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"again\"\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Celsius\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'typing::Convert' for "
        "type Celsius converting to string");

    /* An overlapping generic implement is a duplicate: at
       Box OF integer both would convert to integer. */
    expect_convert_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT typing::Convert OF T FOR Box OF T "
        "WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "GENERIC IMPLEMENT typing::Convert OF integer FOR "
        "Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate implement of trait 'typing::Convert'");

    /* An unqualified convert() call cannot choose a target. */
    expect_convert_error(
        CELSIUS_HEAD
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE boiling: Celsius = "
        "NEW Celsius(degrees: 100.0)\n"
        "\tprint(boiling.convert())\n"
        "END FUNCTION main\n",
        "method 'convert' is ambiguous for type Celsius");

    /* A local Convert trait claiming the same target as
       typing::Convert makes AS ambiguous. */
    expect_convert_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC TRAIT Convert WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T\n"
        "END TRAIT Convert\n"
        "PRIVATE STRUCTURE Celsius:\n"
        "\tPUBLIC MUTABLE VALUE FIELD degrees: float\n"
        "END STRUCTURE Celsius\n"
        "IMPLEMENT typing::Convert OF string FOR Celsius:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"typing\"\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Celsius\n"
        "IMPLEMENT Convert OF string FOR Celsius:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Celsius) "
        "RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"local\"\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Celsius\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE boiling: Celsius = "
        "NEW Celsius(degrees: 100.0)\n"
        "\tprint(boiling AS string)\n"
        "END FUNCTION main\n",
        "conversion from Celsius to string is ambiguous");
}
