#include "../test_util.h"
#include "unity.h"

/* Regression: constructors were spelled Type::new(...), let
   declared immutable bindings, and var declared mutable ones.
   The explicit forms are new Type(...), var for immutable, and
   mutable var for mutable; the removed spellings are diagnosed
   with migration help. */
void test_regression_087_explicit_constructors_and_mutability(void) {
    RunResult result = run_source(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private class Counter:\n"
        "\tpublic value: int\n"
        "\tpublic constructor(start: int):\n"
        "\t\tself.value = start\n"
        "\tend\n"
        "\tpublic function inc(mutable var self: Self) -> void:\n"
        "\t\tself.value = self.value + 1\n"
        "\tend\n"
        "end\n"
        "private class Box<T>:\n"
        "\tprivate value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic function get(self: Self) -> T:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar p: Point = new Point(10, 20)\n"
        "\tvar q: Point = new Point(y: 2, x: 1)\n"
        "\tmutable var c: Counter = new Counter(41)\n"
        "\tc.inc()\n"
        "\tvar boxed: Box<int> = new Box<int>(7)\n"
        "\tprint(p.x + q.y + c.value + boxed.get())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("61\n", result.output);

    result = run_source(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private type Location = Point\n"
        "private function main() -> void:\n"
        "\tvar p: Point = new Location(3, 4)\n"
        "\tprint(p.x + p.y)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("7\n", result.output);

    result = run_source(
        "private function main() -> void:\n"
        "\tlet x: int = 1\n"
        "\tprint(x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error[E0203]"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "the 'let' keyword was removed"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "^^^ 'let' is not a binding keyword"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: write 'var name: type = value'"));

    result = run_source(
        "private struct Point:\n"
        "\tpublic x: int\n"
        "\tpublic y: int\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar p: Point = Point::new(1, 2)\n"
        "\tprint(p.x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "constructor spelling was removed"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "= help: write 'new Point(...)'"));

    result = run_source(
        "private function main() -> void:\n"
        "\tvar x: int = 1\n"
        "\tx = 2\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "cannot assign to 'x' because it is immutable"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "^ immutable binding"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "declare 'x' with 'mutable var'"));

    result = run_source(
        "private function bump(var x: int) -> int:\n"
        "\treturn x + 1\n"
        "end\n"
        "private function main() -> void:\n"
        "\tprint(bump(1))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "mutable var"));

    result = run_source(
        "enable: concise;\n"
        "Point = class x: int | y: int:\n"
        "\tnorm2 = x * x + y * y\n"
        "end\n"
        "main = do\n"
        "\tvar p = Point 3 4\n"
        "\tvar q = new Point(3, 4)\n"
        "\tmutable var total = p.norm2\n"
        "\ttotal = total + q.norm2\n"
        "\tprint total\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("50\n", result.output);
}
