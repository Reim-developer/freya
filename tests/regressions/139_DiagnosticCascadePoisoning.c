#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: one wrong type-argument count produced four
   diagnostics, the last two leaking the unresolved
   parameter name as a real type ("expected T, found integer",
   "print cannot print a value of type T"). A type whose
   arguments cannot be resolved now becomes the error type
   at the root diagnostic, so downstream field access,
   printing, assignment, and argument checks suppress;
   a non-generic type written with stray arguments
   recovers its known type instead. The builtin::
   redirect is poisoned the same way, so print of a hidden
   primitive reports the redirect only. Class, enum, and
   method type-argument counts also carried E0401 where
   struct and function carried E0403; all are E0403 now. */

static int count_occurrences(const char *text,
                             const char *needle) {
    int count = 0;
    const char *at = text;
    while ((at = strstr(at, needle)) != NULL) {
        count++;
        at += strlen(needle);
    }
    return count;
}

void test_regression_139_diagnostic_cascade_poisoning(void) {
    RunResult result = run_source(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE GENERIC CLASS Cell WHERE T: typing::AnyType:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: T):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS Cell\n"
        "PRIVATE GENERIC ENUMERATION Wrap WHERE T: typing::AnyType:\n"
        "\tFull(T)\n"
        "\tEmpty\n"
        "END ENUMERATION Wrap\n"
        "PRIVATE STRUCTURE Plain:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Plain\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE b: Box OF integer AND string = NEW Box OF integer AND string(1)\n"
        "\tprint(b.value)\n"
        "\tIMMUTABLE VALUE VARIABLE a: Cell OF integer AND string = NEW Cell OF integer AND string(1)\n"
        "\tprint(a.get())\n"
        "\tIMMUTABLE VALUE VARIABLE w: Wrap OF integer AND string = Wrap::Full OF integer AND string(1)\n"
        "\tprint(identity OF integer AND string(1))\n"
        "\tIMMUTABLE VALUE VARIABLE p: Plain OF integer = NEW Plain OF integer(x: 41)\n"
        "\tprint(p.x + 1)\n"
        "\tprint(builtin::read_file(\"x\"))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    /* Ten written root sites: Box, Cell, Wrap, and Plain
       annotation plus construction (eight), identity
       (one), and the builtin redirect (one); every one
       E0403 except the E0302 redirect. */
    TEST_ASSERT_EQUAL_INT(
        9, count_occurrences(result.diagnostics,
                             "error[E0403]"));
    TEST_ASSERT_EQUAL_INT(
        1, count_occurrences(result.diagnostics,
                             "error[E0302]"));
    TEST_ASSERT_EQUAL_INT(
        10, count_occurrences(result.diagnostics, "error["));
    /* No unresolved parameter leaks as a type. */
    TEST_ASSERT_NULL(strstr(result.diagnostics, "expected T"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "value of type T"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "has no method"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "PRIVATE fields"));
}
