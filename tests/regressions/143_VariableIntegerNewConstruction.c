#include "unity.h"
#include "../test_util.h"

/* Regression: the binding keyword is 'variable', the 64-bit
   integer type is 'integer', and struct and class construction
   is written only with 'new'. The old spellings and brace
   construction are plain errors with no migration hint, and
   'var' and 'int' are ordinary identifiers. On the previous
   surface the rejected programs below ran and the accepted
   program did not parse, so this test fails there. */

static void expect_rejected_plain(const char *source,
                                  const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle), result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'variable'"));
    TEST_ASSERT_NULL(
        strstr(result.diagnostics, "did you mean 'integer'"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "write 'new"));
}

void test_regression_143_variable_integer_new_construction(void) {
    expect_output(
        "import std::typing from std as typing\n" "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private class Account:\n"
        "\tprivate field owner: string\n"
        "\tprivate field balance: integer\n"
        "\tpublic constructor(owner: string, opening: integer):\n"
        "\t\tself.balance = opening\n"
        "\tend\n"
        "\tpublic function total(self: Account) returns integer:\n"
        "\t\treturn self.balance\n"
        "\tend\n"
        "end\n"
        "private class Duo:\n"
        "\tpublic field first: integer\n"
        "\tpublic field second: integer\n"
        "end\n"
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private structure Tag:\n"
        "\tprivate field text: string\n"
        "end\n"
        "implement Show for Tag:\n"
        "\tpublic function show(self: Tag) returns string:\n"
        "\t\treturn self.text\n"
        "\tend\n"
        "end\n"
        "private function divmod(a: integer, b: integer)"
        " returns (integer, integer):\n"
        "\treturn (a / b, a % b)\n"
        "end\n"
        "private function bump(mutable variable n: integer)"
        " returns integer:\n"
        "\tn += 1\n"
        "\treturn n\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable var: integer = 1\n"
        "\tvariable int: integer = 2\n"
        "\tmutable variable total: integer = var + int\n"
        "\tvariable (q: integer, r: integer) = divmod(17, 5)\n"
        "\tfor mutable variable i: integer in 0..3:\n"
        "\t\ti += 1\n"
        "\t\ttotal += i\n"
        "\tend\n"
        "\tvariable point: Point = new Point(1, 2)\n"
        "\tvariable named: Point = new Point(y: 4, x: 3)\n"
        "\tvariable boxed: Box<integer> ="
        " new Box<integer>(value: 5)\n"
        "\tvariable account: Account ="
        " new Account(opening: 7, owner: \"ada\")\n"
        "\tvariable duo: Duo = new Duo(second: 2, first: 1)\n"
        "\tvariable shown: dynamic Show = new Tag(text: \"tag\")\n"
        "\tvariable scores: Map<string, integer> ="
        " Map<string, integer> { \"a\": 1 }\n"
        "\tvariable seen: Set<integer> = Set<integer> { 1, 2 }\n"
        "\tprint(total + q + r + bump(0))\n"
        "\tprint(point.x + named.y + boxed.value)\n"
        "\tprint(account.total() + duo.first + duo.second)\n"
        "\tprint(shown.show())\n"
        "\tprint(match point { case Point { x: 0, y } => y,"
        " case Point { x, .. } => x })\n"
        "\tprint(integer(2.9) + integer(float(3)))\n"
        "\tprint(len(scores) + len(seen))\n"
        "end\n",
        "15\n"
        "10\n"
        "10\n"
        "tag\n"
        "1\n"
        "5\n"
        "3\n");

    /* Old spellings: plain errors, no migration hint. */
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvar x: integer = 1\n"
        "\tprint(x)\n"
        "end\n",
        "expected a newline after the statement");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tvariable x: int = 1\n"
        "\tprint(x)\n"
        "end\n",
        "unknown type 'int'");
    expect_rejected_plain(
        "private function main() returns void:\n"
        "\tprint(int(2.9))\n"
        "end\n",
        "unknown function 'int'");

    /* Brace construction: struct, all-public class, private
       class, generic, and nested forms all reject plainly. */
    expect_rejected_plain(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = Point { x: 1, y: 2 }\n"
        "\tprint(p.x)\n"
        "end\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "private class Duo:\n"
        "\tpublic field first: integer\n"
        "\tpublic field second: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable d: Duo = Duo { first: 1, second: 2 }\n"
        "\tprint(d.first)\n"
        "end\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "private class Secret:\n"
        "\tprivate field value: integer\n"
        "\tpublic constructor(value: integer)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable s: Secret = Secret { value: 1 }\n"
        "\tprint(1)\n"
        "end\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "import std::typing from std as typing\n" "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable b: Box<integer> ="
        " Box<integer> { value: 1 }\n"
        "\tprint(b.value)\n"
        "end\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint([Point { x: 1, y: 2 }][0].x)\n"
        "end\n",
        "expected ']', found '{'");

    /* Class construction boundaries. */
    expect_error(
        "private class Secret:\n"
        "\tprivate field value: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable s: Secret = new Secret(value: 1)\n"
        "\tprint(1)\n"
        "end\n",
        "has private fields and no constructor");
    expect_error(
        "private class Account:\n"
        "\tprivate field owner: string\n"
        "\tprivate field balance: integer\n"
        "\tpublic constructor(owner: string, opening: integer):\n"
        "\t\tself.balance = opening\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable a: Account ="
        " new Account(owner: \"ada\", balance: 7)\n"
        "\tprint(1)\n"
        "end\n",
        "unknown argument name 'balance'");
    expect_error(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "\tpublic field y: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Point(x: 1)\n"
        "\tprint(p.x)\n"
        "end\n",
        "constructor is missing field 'y'");
    expect_error(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable p: Point = new Point(x: 1, z: 2)\n"
        "\tprint(p.x)\n"
        "end\n",
        "has no field 'z'");
}
