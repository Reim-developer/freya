#include "unity.h"
#include "../test_util.h"

/* Regression: type parameters are declared by the generic
   keyword and a where clause on every declaration kind, with
   and/or bounds, explicit parentheses for mixed bounds, a
   closed set of concrete types, and typing::AnyType as the
   explicitly unconstrained bound. The angle-bracket
   declaration form, a where clause without generic, generic
   without a where clause, a bare parameter, duplicate,
   unused, and undeclared parameters, and a hand-written
   AnyType implement are plain errors. On the previous
   surface the accepted programs did not parse. */

static void expect_plain_error(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["), result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_161_generic_where_any_type(void) {
    expect_output(
        "import std::typing from std as typing\n"
        "private trait Show:\n"
        "\tpublic function show(self: Self) returns string\n"
        "end\n"
        "private trait Clone:\n"
        "\tpublic function clone(self: Self) returns Self\n"
        "end\n"
        "private structure Vec:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement Show for Vec:\n"
        "\tpublic function show(self: Vec) returns string:\n"
        "\t\treturn \"vec\"\n"
        "\tend\n"
        "end\n"
        "implement Eq for Vec:\n"
        "\tpublic function eq(self: Vec, other: Vec) returns boolean:\n"
        "\t\treturn self.x == other.x\n"
        "\tend\n"
        "end\n"
        "private generic structure Box where T: typing::AnyType:\n"
        "\tpublic field value: T\n"
        "end\n"
        "generic implement Box<T> where T: typing::AnyType:\n"
        "\tpublic generic function map(self: Box<T>, f: Function(T) returns U)"
        " where U: typing::AnyType returns Box<U>:\n"
        "\t\treturn new Box<U>(value: f(self.value))\n"
        "\tend\n"
        "end\n"
        "private generic class Holder where T: typing::AnyType:\n"
        "\tprivate field value: T\n"
        "\tpublic constructor(value: T)\n"
        "\tpublic function get(self: Self) returns T:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private generic enumeration Outcome where T: typing::AnyType:\n"
        "\tOk(T)\n"
        "\tEmpty\n"
        "end\n"
        "private generic trait Convert where T: typing::AnyType:\n"
        "\tpublic function convert(self: Self) returns T\n"
        "end\n"
        "generic implement Convert<T> for Box<T> where T: typing::AnyType:\n"
        "\tpublic function convert(self: Box<T>) returns T:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n"
        "private generic function identity(value: T)"
        " where T: typing::AnyType returns T:\n"
        "\treturn value\n"
        "end\n"
        "private generic function describe(value: T)"
        " where T: Show and Eq returns string:\n"
        "\treturn value.show()\n"
        "end\n"
        "private generic function closed(value: T)"
        " where T: integer or string returns string:\n"
        "\treturn \"closed\"\n"
        "end\n"
        "private generic function either(value: T)"
        " where T: (Show and Eq) or Clone returns string:\n"
        "\treturn \"either\"\n"
        "end\n"
        "private generic function pass_closed(value: T)"
        " where T: integer or string returns string:\n"
        "\treturn closed<T>(value)\n"
        "end\n"
        "private generic asynchronous function later(value: T)"
        " where T: typing::AnyType returns Future<T>:\n"
        "\treturn value\n"
        "end\n"
        "private generic generator function once(value: T)"
        " where T: typing::AnyType returns Iterator<T>:\n"
        "\tyield value\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(identity<integer>(42))\n"
        "\tprint(describe<Vec>(new Vec(x: 1)))\n"
        "\tprint(closed<integer>(3))\n"
        "\tprint(closed<string>(\"s\"))\n"
        "\tprint(either<Vec>(new Vec(x: 2)))\n"
        "\tprint(pass_closed<string>(\"x\"))\n"
        "\tvariable boxed: Box<integer> = new Box<integer>(value: 3)\n"
        "\tprint(boxed.map<integer, string>(anonymous function"
        " (x: integer) returns string => \"n\").value)\n"
        "\tprint(new Holder<integer>(7).get())\n"
        "\tvariable outcome: Outcome<integer> = Outcome<integer>::Ok(9)\n"
        "\tmatch outcome:\n"
        "\t\tcase Ok(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tend\n"
        "\t\tcase Empty:\n"
        "\t\t\tprint(0)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(boxed.convert())\n"
        "end\n",
        "42\nvec\nclosed\nclosed\neither\nclosed\nn\n7\n9\n3\n");

    /* The angle-bracket declaration form is a plain error. */
    expect_plain_error(
        "private function f<T>(x: T) returns T:\n"
        "\treturn x\n"
        "end\n");
    expect_plain_error(
        "private structure Box<T>:\n"
        "\tpublic field value: T\n"
        "end\n");
    expect_plain_error(
        "private structure Box:\n"
        "\tpublic field value: integer\n"
        "end\n"
        "implement<T> Box:\n"
        "\tpublic function get(self: Box) returns integer:\n"
        "\t\treturn self.value\n"
        "\tend\n"
        "end\n");

    /* A where clause without generic, and generic without a
       where clause. */
    expect_plain_error(
        "private function f(x: T) where T: Ord returns T:\n"
        "\treturn x\n"
        "end\n");
    expect_plain_error(
        "import std::typing from std as typing\n"
        "private generic function f(x: T) returns T:\n"
        "\treturn x\n"
        "end\n");
    expect_plain_error(
        "private generic function f(x: integer) returns integer:\n"
        "\treturn x\n"
        "end\n");
    expect_plain_error(
        "import std::typing from std as typing\n"
        "private generic structure Box:\n"
        "\tpublic field value: integer\n"
        "end\n");

    /* A bare parameter with no bound entry. */
    expect_plain_error(
        "private generic function f(x: T) where T returns T:\n"
        "\treturn x\n"
        "end\n");

    /* Mixed and/or without parentheses. */
    expect_plain_error(
        "private generic function f(x: T)"
        " where T: Show and Eq or Clone returns T:\n"
        "\treturn x\n"
        "end\n");

    /* Duplicate, unused, and undeclared parameters. */
    expect_plain_error(
        "import std::typing from std as typing\n"
        "private generic function f(x: T)"
        " where T: typing::AnyType, T: typing::AnyType returns T:\n"
        "\treturn x\n"
        "end\n");
    expect_plain_error(
        "import std::typing from std as typing\n"
        "private generic function f(x: integer)"
        " where T: typing::AnyType returns integer:\n"
        "\treturn x\n"
        "end\n");
    expect_plain_error(
        "private function f(x: T) returns T:\n"
        "\treturn x\n"
        "end\n");

    /* Bound violations: closed set and trait bound. */
    expect_plain_error(
        "private generic function f(x: T)"
        " where T: integer or string returns string:\n"
        "\treturn \"x\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f<boolean>(true))\n"
        "end\n");
    expect_plain_error(
        "private generic function f(x: T) where T: Ord returns T:\n"
        "\treturn x\n"
        "end\n"
        "private structure Vec:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(f<Vec>(new Vec(x: 1)).x)\n"
        "end\n");

    /* AnyType cannot be implemented by hand, and the typing
       import is required to name it. */
    expect_plain_error(
        "import std::typing from std as typing\n"
        "private structure Vec:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "implement typing::AnyType for Vec:\n"
        "end\n");
    expect_plain_error(
        "private generic function f(x: T)"
        " where T: typing::AnyType returns T:\n"
        "\treturn x\n"
        "end\n");
}
