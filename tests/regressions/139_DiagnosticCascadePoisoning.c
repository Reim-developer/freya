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
        "import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private generic class Cell where T: typing::AnyType:\n"
        "\tprivate field value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic function get(self: Self) returns T:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private generic enumeration Wrap where T: typing::AnyType:\n"
        "\tFull(T)\n"
        "\tEmpty\n"
        "end\n"
        "private structure Plain:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private generic function identity(value: T) where T: typing::AnyType returns T:\n"
        "\treturn value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable b: Box<integer, string> = "
        "new Box<integer, string>(1)\n"
        "\tprint(b.value)\n"
        "\tvariable a: Cell<integer, string> = "
        "new Cell<integer, string>(1)\n"
        "\tprint(a.get())\n"
        "\tvariable w: Wrap<integer, string> = "
        "Wrap<integer, string>::Full(1)\n"
        "\tprint(identity<integer, string>(1))\n"
        "\tvariable p: Plain<integer> = new Plain<integer>(x: 41)\n"
        "\tprint(p.x + 1)\n"
        "\tprint(builtin::read_file(\"x\"))\n"
        "end\n");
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
        strstr(result.diagnostics, "private fields"));
}
