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
        "FROM std IMPORT typing\n"
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE CLASS Account:\n"
        "\tPRIVATE MUTABLE VALUE FIELD owner: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD balance: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE owner: string, IMMUTABLE VALUE opening: integer):\n"
        "\t\tBIND owner TO SELF.owner\n"
        "\t\tBIND opening TO SELF.balance\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION total(IMMUTABLE VALUE SELF: Account) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.balance\n"
        "\tEND FUNCTION total\n"
        "END CLASS Account\n"
        "PRIVATE CLASS Duo:\n"
        "\tPUBLIC MUTABLE VALUE FIELD first: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD second: integer\n"
        "END CLASS Duo\n"
        "PRIVATE TRAIT Show:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: SELF) RETURNS IMMUTABLE VALUE string\n"
        "END TRAIT Show\n"
        "PRIVATE STRUCTURE Tag:\n"
        "\tPRIVATE MUTABLE VALUE FIELD text: string\n"
        "END STRUCTURE Tag\n"
        "IMPLEMENT Show FOR Tag:\n"
        "\tPUBLIC FUNCTION show(IMMUTABLE VALUE SELF: Tag) RETURNS IMMUTABLE VALUE string:\n"
        "\t\tRETURN SELF.text\n"
        "\tEND FUNCTION show\n"
        "END IMPLEMENT Tag\n"
        "PRIVATE FUNCTION divmod(IMMUTABLE VALUE a: integer, IMMUTABLE VALUE b: integer) RETURNS IMMUTABLE VALUE (integer, integer):\n"
        "\tRETURN (a / b, a % b)\n"
        "END FUNCTION divmod\n"
        "PRIVATE FUNCTION bump(MUTABLE VALUE n: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND n + 1 TO n\n"
        "\tRETURN n\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE var: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE int: integer = 2\n"
        "\tMUTABLE VALUE VARIABLE total: integer = var + int\n"
        "\tVARIABLE (IMMUTABLE VALUE q: integer, IMMUTABLE VALUE r: integer) = divmod(17, 5)\n"
        "\tFOR MUTABLE VALUE i: integer IN 0..3:\n"
        "\t\tBIND i + 1 TO i\n"
        "\t\tBIND total + i TO total\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE point: Point = NEW Point(1, 2)\n"
        "\tIMMUTABLE VALUE VARIABLE named: Point = NEW Point(y: 4, x: 3)\n"
        "\tIMMUTABLE VALUE VARIABLE boxed: Box OF integer = NEW Box OF integer(value: 5)\n"
        "\tIMMUTABLE VALUE VARIABLE account: Account = NEW Account(opening: 7, owner: \"ada\")\n"
        "\tIMMUTABLE VALUE VARIABLE duo: Duo = NEW Duo(second: 2, first: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE shown: SHARED DYNAMIC Show = NEW Tag(text: \"tag\") AS SHARED DYNAMIC Show\n"
        "\tIMMUTABLE VALUE VARIABLE scores: Map OF string TO integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tIMMUTABLE VALUE VARIABLE seen: Set OF integer = Set OF integer { 1, 2 }\n"
        "\tprint(total + q + r + bump(0))\n"
        "\tprint(point.x + named.y + boxed.value)\n"
        "\tprint(account.total() + duo.first + duo.second)\n"
        "\tprint(shown.show())\n"
        "\tprint(MATCH point { CASE Point { x: 0, y: IMMUTABLE VALUE y } THEN y, CASE Point { x: IMMUTABLE VALUE x, .. } THEN x })\n"
        "\tprint((2.9 AS integer) + ((3 AS float) AS integer))\n"
        "\tprint(len(scores) + len(seen))\n"
        "END FUNCTION main\n",
        "15\n"
        "10\n"
        "10\n"
        "tag\n"
        "1\n"
        "5\n"
        "3\n");

    /* Old spellings: plain errors, no migration hint. */
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tvar x: integer = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        "expected a newline after the statement");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: int = 1\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        "unknown type 'int'");
    expect_rejected_plain(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(int(2.9))\n"
        "END FUNCTION main\n",
        "unknown function 'int'");

    /* Brace construction: struct, all-public class, private
       class, generic, and nested forms all reject plainly. */
    expect_rejected_plain(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = Point { x: 1, y: 2 }\n"
        "\tprint(p.x)\n"
        "END FUNCTION main\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "PRIVATE CLASS Duo:\n"
        "\tPUBLIC MUTABLE VALUE FIELD first: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD second: integer\n"
        "END CLASS Duo\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE d: Duo = Duo { first: 1, second: 2 }\n"
        "\tprint(d.first)\n"
        "END FUNCTION main\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "PRIVATE CLASS Secret:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE value: integer):\n"
        "\t\tBIND value TO SELF.value\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Secret\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: Secret = Secret { value: 1 }\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE b: Box OF integer = Box OF integer { value: 1 }\n"
        "\tprint(b.value)\n"
        "END FUNCTION main\n",
        "expected a newline after the statement, found '{'");
    expect_rejected_plain(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(ARRAY Point { x: 1, y: 2 } END AT 0.x)\n"
        "END FUNCTION main\n",
        "expected 'END' to close the array literal, found '{'");

    /* Class construction boundaries. */
    expect_error(
        "PRIVATE CLASS Secret:\n"
        "\tPRIVATE MUTABLE VALUE FIELD value: integer\n"
        "END CLASS Secret\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE s: Secret = NEW Secret(value: 1)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "has private fields and no constructor");
    expect_error(
        "PRIVATE CLASS Account:\n"
        "\tPRIVATE MUTABLE VALUE FIELD owner: string\n"
        "\tPRIVATE MUTABLE VALUE FIELD balance: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE owner: string, IMMUTABLE VALUE opening: integer):\n"
        "\t\tBIND owner TO SELF.owner\n"
        "\t\tBIND opening TO SELF.balance\n"
        "\tEND CONSTRUCTOR\n"
        "END CLASS Account\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Account = NEW Account(owner: \"ada\", balance: 7)\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unknown argument name 'balance'");
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD y: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = NEW Point(x: 1)\n"
        "\tprint(p.x)\n"
        "END FUNCTION main\n",
        "construction is missing field 'y'");
    expect_error(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: Point = NEW Point(x: 1, z: 2)\n"
        "\tprint(p.x)\n"
        "END FUNCTION main\n",
        "has no field 'z'");
}
