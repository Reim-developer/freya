#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: overload validation grouped every free
   function and every inherent method by scanning all
   earlier and later declarations, so checking a program
   with thousands of plain functions or structures paid
   quadratic time even with no overload set at all.
   Grouping now indexes only the names some member marks
   OVERLOAD, with the alpha-canonical receiver in the
   method group key. The cases below lock what that
   indexing must not change: a group is ordered by its
   first member, plain or marked, members keep declaration
   order, receivers differing only in a type parameter
   name are one set, distinct receivers and the static
   category stay separate sets, and the plain-method
   overlap diagnostic still fires. Grouping by first
   marked member, by method name alone, or by the written
   receiver text each fail one of these cases. */

static void assert_diag_order(const char *source,
                              const char *first,
                              const char *second) {
    RunResult result = run_source_options(source, 0, 1);
    const char *first_at;
    const char *second_at;
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    first_at = strstr(result.diagnostics, first);
    second_at = strstr(result.diagnostics, second);
    TEST_ASSERT_NOT_NULL_MESSAGE(first_at, result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(second_at, result.diagnostics);
    TEST_ASSERT_TRUE_MESSAGE(first_at < second_at,
                             result.diagnostics);
}

void test_regression_189_checker_overload_grouping(void) {
    /* The alpha group starts at its plain member, before
       the first marked beta member, so its diagnostic
       comes first even though beta is marked first. */
    assert_diag_order(
        "PRIVATE FUNCTION alpha(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x\n"
        "END FUNCTION alpha\n"
        "PRIVATE OVERLOAD FUNCTION beta(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x\n"
        "END FUNCTION beta\n"
        "PRIVATE OVERLOAD FUNCTION alpha(IMMUTABLE VALUE x: string) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION alpha\n"
        "PRIVATE OVERLOAD FUNCTION beta(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION beta\n"
        "PRIVATE OVERLOAD FUNCTION alpha(IMMUTABLE VALUE x: boolean) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION alpha\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(alpha(1))\n"
        "END FUNCTION main\n",
        "'alpha' shares its name with an overload set",
        "overload member 'beta(x: integer) returns integer' "
        "duplicates");
    /* The same order rule across receivers: the Gamma
       group starts at its plain member, before the marked
       Beta members. */
    assert_diag_order(
        "PRIVATE STRUCTURE Beta:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Beta\n"
        "PRIVATE STRUCTURE Gamma:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Gamma\n"
        "IMPLEMENT Gamma:\n"
        "\tPUBLIC FUNCTION pick(IMMUTABLE VALUE SELF: Gamma, IMMUTABLE VALUE key: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION pick\n"
        "END IMPLEMENT Gamma\n"
        "IMPLEMENT Beta:\n"
        "\tPUBLIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE SELF: Beta, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION pick\n"
        "\tPUBLIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE SELF: Beta, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key + 1\n"
        "\tEND FUNCTION pick\n"
        "END IMPLEMENT Beta\n"
        "IMPLEMENT Gamma:\n"
        "\tPUBLIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE SELF: Gamma, "
        "IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION pick\n"
        "\tPUBLIC OVERLOAD FUNCTION pick(IMMUTABLE VALUE SELF: Gamma, "
        "IMMUTABLE VALUE key: boolean) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 1\n"
        "\tEND FUNCTION pick\n"
        "END IMPLEMENT Gamma\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "'pick' shares its name with an overload set;",
        "overload member 'pick(key: integer) returns "
        "integer' duplicates");
    /* Box OF T and Box OF U are one set: the parameter
       name does not split it into two partnerless sets. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "GENERIC IMPLEMENT Box OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Box OF T, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Box\n"
        "GENERIC IMPLEMENT Box OF U WHERE U: "
        "typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Box OF U, "
        "IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE b: Box OF integer = NEW Box OF integer"
        "(value: 7)\n"
        "\tprint(b.get(5))\n"
        "\tprint(b.get(\"abc\"))\n"
        "END FUNCTION main\n",
        "5\n3\n");
    /* A plain member on a concrete instantiation still
       overlaps the generic set. */
    expect_error(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC STRUCTURE Box WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC MUTABLE VALUE FIELD value: T\n"
        "END STRUCTURE Box\n"
        "IMPLEMENT Box OF integer:\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Box OF integer, "
        "IMMUTABLE VALUE key: float) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN 0\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Box\n"
        "GENERIC IMPLEMENT Box OF T WHERE T: "
        "typing::AnyType:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Box OF T, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Box OF T, "
        "IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Box\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "shares its name with an overload set on an "
        "instantiation of its receiver");
    /* Distinct concrete receivers sharing one method name
       are not one set: plain members beside another
       receiver's overload set stay valid, and the set
       resolves on its own receiver. */
    expect_output(
        "PRIVATE STRUCTURE Alpha:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Alpha\n"
        "PRIVATE STRUCTURE Beta:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Beta\n"
        "PRIVATE STRUCTURE Gamma:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Gamma\n"
        "IMPLEMENT Alpha:\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Alpha, IMMUTABLE VALUE key: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x + key\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Alpha\n"
        "IMPLEMENT Beta:\n"
        "\tPUBLIC FUNCTION get(IMMUTABLE VALUE SELF: Beta, IMMUTABLE VALUE key: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x + key\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Beta\n"
        "IMPLEMENT Gamma:\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Gamma, "
        "IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x + key\n"
        "\tEND FUNCTION get\n"
        "\tPUBLIC OVERLOAD FUNCTION get(IMMUTABLE VALUE SELF: Gamma, "
        "IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.x + len(key)\n"
        "\tEND FUNCTION get\n"
        "END IMPLEMENT Gamma\n"
        "PRIVATE FUNCTION plain0(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tRETURN x\n"
        "END FUNCTION plain0\n"
        "PRIVATE FUNCTION plain1(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE "
        "integer:\n"
        "\tRETURN x + 1\n"
        "END FUNCTION plain1\n"
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE x: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x\n"
        "END FUNCTION render\n"
        "PRIVATE OVERLOAD FUNCTION render(IMMUTABLE VALUE x: string) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN len(x)\n"
        "END FUNCTION render\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE a: Alpha = NEW Alpha(x: 1)\n"
        "\tIMMUTABLE VALUE VARIABLE b: Beta = NEW Beta(x: 2)\n"
        "\tIMMUTABLE VALUE VARIABLE g: Gamma = NEW Gamma(x: 3)\n"
        "\tprint(a.get(10))\n"
        "\tprint(b.get(10))\n"
        "\tprint(g.get(10))\n"
        "\tprint(g.get(\"abcd\"))\n"
        "\tprint(plain0(1) + plain1(1))\n"
        "\tprint(render(1) + render(\"abc\"))\n"
        "END FUNCTION main\n",
        "11\n12\n13\n7\n3\n4\n");
    /* The static category is a separate set from the
       instance method of the same name. */
    expect_output(
        "PRIVATE CLASS Counter:\n"
        "\tPRIVATE MUTABLE VALUE FIELD n: integer\n"
        "\tPUBLIC CONSTRUCTOR(IMMUTABLE VALUE n: integer):\n"
        "\t\tBIND n TO SELF.n\n"
        "\tEND CONSTRUCTOR\n"
        "\tPUBLIC FUNCTION make(IMMUTABLE VALUE SELF: SELF, IMMUTABLE VALUE key: integer) "
        "RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN SELF.n + key\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC STATIC OVERLOAD FUNCTION make"
        "(IMMUTABLE VALUE key: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN key\n"
        "\tEND FUNCTION make\n"
        "\tPUBLIC STATIC OVERLOAD FUNCTION make"
        "(IMMUTABLE VALUE key: string) RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN len(key)\n"
        "\tEND FUNCTION make\n"
        "END CLASS Counter\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE c: Counter = NEW Counter(10)\n"
        "\tprint(c.make(1))\n"
        "\tprint(Counter::make(2))\n"
        "\tprint(Counter::make(\"abc\"))\n"
        "END FUNCTION main\n",
        "11\n2\n3\n");
}
