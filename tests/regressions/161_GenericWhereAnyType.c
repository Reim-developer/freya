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
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(SELF: SELF) RETURNS string\n"
        "END TRAIT Show\n"
        "PRIVATE TRAIT Clone:\n"
        "\tPUBLIC FUNCTION clone(SELF: SELF) RETURNS SELF\n"
        "END TRAIT Clone\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(SELF: Vec) RETURNS string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "IMPLEMENT Eq FOR Vec:\n"
        "\tPUBLIC FUNCTION eq(SELF: Vec, other: Vec) RETURNS boolean:\n"
        "\t\tRETURN SELF.x EQUAL other.x\n"
        "\tEND FUNCTION eq\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC GENERIC FUNCTION map(SELF: Box OF T, f: Function(T) RETURNS U) WHERE U: typing::AnyType RETURNS Box OF U:\n"
        "\t\tRETURN NEW Box OF U(value: f(SELF.value))\n"
        "\tEND FUNCTION map\n"
        "END IMPLEMENT Box\n"
        "PRIVATE GENERIC CLASS Holder WHERE T: typing::AnyType:\n"
        "\tPRIVATE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(value: T)\n"
        "\tPUBLIC FUNCTION get(SELF: SELF) RETURNS T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS Holder\n"
        "PRIVATE GENERIC ENUMERATION Outcome WHERE T: typing::AnyType:\n"
        "\tOk(T)\n"
        "\tEmpty\n"
        "END ENUMERATION Outcome\n"
        "PRIVATE GENERIC TRAIT Convert WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(SELF: SELF) RETURNS T\n"
        "END TRAIT Convert\n"
        "GENERIC IMPLEMENT Convert OF T FOR Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(SELF: Box OF T) RETURNS T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "PRIVATE GENERIC FUNCTION identity(value: T) WHERE T: typing::AnyType RETURNS T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE GENERIC FUNCTION describe(value: T) WHERE T: Show AND Eq RETURNS string:\n"
        "\tRETURN value.show()\n"
        "END FUNCTION describe\n"
        "PRIVATE GENERIC FUNCTION closed(value: T) WHERE T: integer OR string RETURNS string:\n"
        "\tRETURN \"closed\"\n"
        "END FUNCTION closed\n"
        "PRIVATE GENERIC FUNCTION either(value: T) WHERE T: (Show AND Eq) OR Clone RETURNS string:\n"
        "\tRETURN \"either\"\n"
        "END FUNCTION either\n"
        "PRIVATE GENERIC FUNCTION pass_closed(value: T) WHERE T: integer OR string RETURNS string:\n"
        "\tRETURN closed OF T(value)\n"
        "END FUNCTION pass_closed\n"
        "PRIVATE GENERIC ASYNCHRONOUS FUNCTION later(value: T) WHERE T: typing::AnyType RETURNS Future OF T:\n"
        "\tRETURN value\n"
        "END FUNCTION later\n"
        "PRIVATE GENERIC GENERATOR FUNCTION once(value: T) WHERE T: typing::AnyType RETURNS Iterator OF T:\n"
        "\tYIELD value\n"
        "END FUNCTION once\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(identity OF integer(42))\n"
        "\tprint(describe OF Vec(NEW Vec(x: 1)))\n"
        "\tprint(closed OF integer(3))\n"
        "\tprint(closed OF string(\"s\"))\n"
        "\tprint(either OF Vec(NEW Vec(x: 2)))\n"
        "\tprint(pass_closed OF string(\"x\"))\n"
        "\tVARIABLE boxed: Box OF integer = NEW Box OF integer(value: 3)\n"
        "\tprint(boxed.map OF integer AND string(ANONYMOUS FUNCTION (x: integer) RETURNS string THEN \"n\").value)\n"
        "\tprint(NEW Holder OF integer(7).get())\n"
        "\tVARIABLE outcome: Outcome OF integer = Outcome::Ok OF integer(9)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Ok(v):\n"
        "\t\t\tprint(v)\n"
        "\t\tEND\n"
        "\t\tCASE Empty:\n"
        "\t\t\tprint(0)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(boxed.convert())\n"
        "END FUNCTION main\n",
        "42\nvec\nclosed\nclosed\neither\nclosed\nn\n7\n9\n3\n");

    /* The angle-bracket declaration form is a plain error. */
    expect_plain_error(
        "PRIVATE FUNCTION f OF T(x: T) RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "PRIVATE STRUCTURE Box OF T:\n"
        "\tPUBLIC FIELD value: T\n"
        "END STRUCTURE Box\n");
    expect_plain_error(
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC FIELD value: integer\n"
        "END STRUCTURE Box\n"
        "IMPLEMENT OF T Box:\n"
        "\tPUBLIC FUNCTION get(SELF: Box) RETURNS integer:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END\n");

    /* A where clause without generic, and generic without a
       where clause. */
    expect_plain_error(
        "PRIVATE FUNCTION f(x: T) WHERE T: Ord RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC FUNCTION f(x: T) RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(x: integer) RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC STRUCTURE Box:\n"
        "\tPUBLIC FIELD value: integer\n"
        "END STRUCTURE Box\n");

    /* A bare parameter with no bound entry. */
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(x: T) WHERE T RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");

    /* Mixed and/or without parentheses. */
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(x: T) WHERE T: Show AND Eq OR Clone RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");

    /* Duplicate, unused, and undeclared parameters. */
    expect_plain_error(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC FUNCTION f(x: T) WHERE T: typing::AnyType, T: typing::AnyType RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE GENERIC FUNCTION f(x: integer) WHERE T: typing::AnyType RETURNS integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "PRIVATE FUNCTION f(x: T) RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");

    /* Bound violations: closed set and trait bound. */
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(x: T) WHERE T: integer OR string RETURNS string:\n"
        "\tRETURN \"x\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f OF boolean(TRUE))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(x: T) WHERE T: Ord RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(f OF Vec(NEW Vec(x: 1)).x)\n"
        "END FUNCTION main\n");

    /* AnyType cannot be implemented by hand, and the typing
       import is required to name it. */
    expect_plain_error(
        "IMPORT std::typing FROM std AS typing\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT typing::AnyType FOR Vec:\n"
        "END IMPLEMENT Vec\n");
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(x: T) WHERE T: typing::AnyType RETURNS T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
}
