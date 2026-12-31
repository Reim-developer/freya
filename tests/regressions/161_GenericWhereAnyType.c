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
        "FROM std IMPORT typing\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE TRAIT Clone:\n"
        "\tPUBLIC FUNCTION clone(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE SELF\n"
        "END TRAIT Clone\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT Show FOR Vec:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Vec) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN \"vec\"\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Vec\n"
        "IMPLEMENT Eq FOR Vec:\n"
        "\tPUBLIC FUNCTION eq(IMMUTABLE VALUE SELF: Vec, IMMUTABLE VALUE other: Vec) RETURNS IMMUTABLE VALUE boolean:\n"
        "\t\tRETURN SELF.x EQUAL other.x\n"
        "\tEND FUNCTION eq\n"
        "END IMPLEMENT Vec\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC GENERIC FUNCTION map(IMMUTABLE VALUE SELF: Box OF T, IMMUTABLE VALUE f: Function(IMMUTABLE VALUE T) RETURNS IMMUTABLE VALUE U) WHERE U: typing::AnyType RETURNS IMMUTABLE VALUE Box OF U:\n"
        "\t\tRETURN NEW Box OF U(value: f(SELF.value))\n"
        "\tEND FUNCTION map\n"
        "END IMPLEMENT Box\n"
        "PRIVATE GENERIC CLASS Holder WHERE T: typing::AnyType:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: T\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: T):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END CLASS Holder\n"
        "PRIVATE GENERIC ENUMERATION Outcome WHERE T: typing::AnyType:\n"
        "\tOk(T)\n"
        "\tEmpty\n"
        "END ENUMERATION Outcome\n"
        "PRIVATE GENERIC TRAIT Convert WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE T\n"
        "END TRAIT Convert\n"
        "GENERIC IMPLEMENT Convert OF T FOR Box OF T WHERE T: typing::AnyType:\n"
        "\tPUBLIC FUNCTION convert(IMMUTABLE VALUE SELF: Box OF T) RETURNS IMMUTABLE VALUE T:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION convert\n"
        "END IMPLEMENT Box\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE GENERIC FUNCTION describe(IMMUTABLE VALUE value: T) WHERE T: Show AND Eq RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN value.show()\n"
        "END FUNCTION describe\n"
        "PRIVATE GENERIC FUNCTION closed(IMMUTABLE VALUE value: T) WHERE T: integer OR string RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"closed\"\n"
        "END FUNCTION closed\n"
        "PRIVATE GENERIC FUNCTION either(IMMUTABLE VALUE value: T) WHERE T: (Show AND Eq) OR Clone RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"either\"\n"
        "END FUNCTION either\n"
        "PRIVATE GENERIC FUNCTION pass_closed(IMMUTABLE VALUE value: T) WHERE T: integer OR string RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN closed OF T(value)\n"
        "END FUNCTION pass_closed\n"
        "PRIVATE GENERIC ASYNCHRONOUS FUNCTION later(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Future OF T:\n"
        "\tRETURN value\n"
        "END FUNCTION later\n"
        "PRIVATE GENERIC GENERATOR FUNCTION once(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE Iterator OF T:\n"
        "\tYIELD value\n"
        "END FUNCTION once\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(identity OF integer(42))\n"
        "\tprint(describe OF Vec(NEW Vec(x: 1)))\n"
        "\tprint(closed OF integer(3))\n"
        "\tprint(closed OF string(\"s\"))\n"
        "\tprint(either OF Vec(NEW Vec(x: 2)))\n"
        "\tprint(pass_closed OF string(\"x\"))\n"
        "\tIMMUTABLE VALUE VARIABLE boxed: Box OF integer = NEW Box OF integer(value: 3)\n"
        "\tprint(boxed.map OF integer AND string(ANONYMOUS FUNCTION (IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE string THEN \"n\").value)\n"
        "\tprint(NEW Holder OF integer(7).get())\n"
        "\tIMMUTABLE VALUE VARIABLE outcome: Outcome OF integer = Outcome::Ok OF integer(9)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Ok(IMMUTABLE VALUE v):\n"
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
        "PRIVATE FUNCTION f OF T(x: T) RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "PRIVATE STRUCTURE Box OF T:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n");
    expect_plain_error(
        "PRIVATE STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Box\n"
        "IMPLEMENT OF T Box:\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Box) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.value\n"
        "\tEND FUNCTION get\n"
        "END\n");

    /* A where clause without generic, and generic without a
       where clause. */
    expect_plain_error(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: Ord RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: integer\n"
        "END STRUCTURE Box\n");

    /* A bare parameter with no bound entry. */
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");

    /* Mixed and/or without parentheses. */
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: Show AND Eq OR Clone RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");

    /* Duplicate, unused, and undeclared parameters. */
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: typing::AnyType, T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: integer) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
    expect_plain_error(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: T) RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");

    /* Bound violations: closed set and trait bound. */
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: integer OR string RETURNS IMMUTABLE VALUE string:\n"
        "\tRETURN \"x\"\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF boolean(TRUE))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: Ord RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(f OF Vec(NEW Vec(x: 1)).x)\n"
        "END FUNCTION main\n");

    /* AnyType cannot be implemented by hand, and the typing
       import is required to name it. */
    expect_plain_error(
        "FROM std IMPORT typing\n"
        "PRIVATE STRUCTURE Vec:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Vec\n"
        "IMPLEMENT typing::AnyType FOR Vec:\n"
        "END IMPLEMENT Vec\n");
    expect_plain_error(
        "PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN x\n"
        "END FUNCTION f\n");
}
