#include "../test_util.h"
#include "unity.h"

/* Regression: constructors were spelled Type::new(...) and let
   declared immutable bindings. The explicit forms are
   new Type(...), variable for immutable, and mutable variable
   for mutable; the removed spellings are diagnosed with
   migration help, and a bare variable parameter is not valid. */
void test_regression_087_explicit_constructors_and_mutability(void) {
    RunResult result = run_source(
        "import std::typing from std as typing\n" "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private class Counter:\n"
        "\tpublic field value: integer\n"
        "\tpublic constructor(start: integer):\n"
        "\t\tself.value = start\n"
        "\tend\n"
        "\tpublic function inc(mutable variable self: Self) returns void:\n"
        "\t\tself.value = self.value + 1\n"
        "\tend\n"
        "end\n"
        "private generic class Box where T: typing::AnyType:\n"
        "\tprivate field value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic function get(self: Self) returns T:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Point(10, 20)\n"
        "\tvariable q: Point = new Point(y: 2, x: 1)\n"
        "\tmutable variable c: Counter = new Counter(41)\n"
        "\tc.inc()\n"
        "\tvariable boxed: Box<integer> = new Box<integer>(7)\n"
        "\tprint(p.x + q.y + c.value + boxed.get())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("61\n", result.output);

    result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private type Location = Point\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Location(3, 4)\n"
        "\tprint(p.x + p.y)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("7\n", result.output);

    result = run_source(
        "private function main() returns void:\n"
        "\tlet x: integer = 1\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0201]"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));

    result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = Point::new(1, 2)\n"
        "\tprint(p.x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "constructor spelling was removed"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: write 'new Point(...)'"));

    result = run_source(
        "private function main() returns void:\n"
        "\tvariable x: integer = 1\n"
        "\tx = 2\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "cannot assign to 'x' because it is immutable"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "^ immutable binding"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "declare 'x' with 'mutable variable'"));

    result = run_source(
        "private function bump(variable x: integer) returns integer:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(bump(1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "mutable variable"));
}
