#include "../test_util.h"
#include "unity.h"

/* Regression: constructors were spelled Type::new(...) and let
   declared immutable bindings. The explicit forms are
   new Type(...), variable for immutable, and mutable variable
   for mutable; the removed spellings are diagnosed with
   migration help, and a bare variable parameter is not valid. */
void test_regression_087_explicit_constructors_and_mutability(void) {
    RunResult result = run_source(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE CLASS Counter:\n"
        "\tPUBLIC FIELD value: integer\n"
        "\tPUBLIC CONSTRUCTOR(start: integer):\n"
        "\t\tBIND start TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION inc(MUTABLE VARIABLE SELF: SELF) RETURNS void:\n"
        "\t\tBIND SELF.value + 1 TO SELF.value\n"
        "\tEND FUNCTION inc\n"
        "END CLASS Counter\n"
        "PRIVATE GENERIC CLASS Box WHERE T: typing::AnyType:\n"
        "\tPRIVATE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(value: T)\n"
        "\tPUBLIC FUNCTION get(SELF: SELF) RETURNS T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS Box\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: Point = NEW Point(10, 20)\n"
        "\tVARIABLE q: Point = NEW Point(y: 2, x: 1)\n"
        "\tMUTABLE VARIABLE c: Counter = NEW Counter(41)\n"
        "\tc.inc()\n"
        "\tVARIABLE boxed: Box OF integer = NEW Box OF integer(7)\n"
        "\tprint(p.x + q.y + c.value + boxed.get())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("61\n", result.output);

    result = run_source(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE TYPE Location = Point\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: Point = NEW Location(3, 4)\n"
        "\tprint(p.x + p.y)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("7\n", result.output);

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tlet x: integer = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0201]"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));

    result = run_source(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC FIELD x: integer\n"
        "\tPUBLIC FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE p: Point = Point::NEW(1, 2)\n"
        "\tprint(p.x)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "is not a constructor expression"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "error["));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE x: integer = 1\n"
        "\tBIND 2 TO x\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "cannot assign to 'x' because it is immutable"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "^ immutable binding"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "declare 'x' with 'MUTABLE VARIABLE'"));

    result = run_source(
        "PRIVATE FUNCTION bump(VARIABLE x: integer) RETURNS integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(bump(1))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "MUTABLE VARIABLE"));
}
