#include "unity.h"
#include "../test_util.h"

/* Regression: the macro system (MACRO_RULES, MACRO with
   COMPTIME helpers and quote forms, and the TEMPLATE typed
   macro) was removed because expansion is not explicit:
   the call site did not show what code ran. Every old form
   is a plain parse error with no migration hint, in
   declaration, expression, statement, item, type, and
   pattern position. The words themselves are ordinary
   identifiers again, and the explicit functions and
   generics that replace the old example keep its exact
   output. On the previous surface every rejected program
   below ran, so this test fails there. */

static void expect_plain_error(const char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "error["),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "E1201"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "E1202"));
}

void test_regression_197_macro_template_removed(void) {
    /* Declarative rules and their invocation. */
    expect_plain_error(
        "PRIVATE MACRO_RULES! sum:\n"
        "\t() THEN { 0 }\n"
        "\t($first:EXPR $(, $rest:EXPR)*) THEN { $first + sum!($($rest),*) }\n"
        "END MACRO_RULES sum\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(sum!(1, 2, 3, 4))\n"
        "END FUNCTION main\n");

    /* The typed template, in expression and item position. */
    expect_plain_error(
        "PRIVATE TEMPLATE twice(value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN value + value\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(twice!(21))\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE TEMPLATE make_getter(name: IDENT, IMMUTABLE VALUE value: EXPR):\n"
        "\tPRIVATE FUNCTION name() RETURNS IMMUTABLE VALUE integer:\n"
        "\t\tRETURN value\n"
        "\tEND FUNCTION name\n"
        "END\n"
        "make_getter!(answer, 42)\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(answer())\n"
        "END FUNCTION main\n");

    /* The AST macro with its comptime helper and quote. */
    expect_plain_error(
        "PRIVATE COMPTIME FUNCTION double_node(IMMUTABLE VALUE node: Ast) RETURNS IMMUTABLE VALUE Ast:\n"
        "\tRETURN quote($(node) + $(node))\n"
        "END FUNCTION double_node\n"
        "PRIVATE MACRO doubled(node: AST) RETURNS IMMUTABLE VALUE AST:\n"
        "\tRETURN double_node(node)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(doubled!(21))\n"
        "END FUNCTION main\n");

    /* Invocation in statement, type, and pattern position,
       and a fragment dollar in an expression. */
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tbump!()\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE value: deep!()) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH 1:\n"
        "\t\tCASE some!(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
    expect_plain_error(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint($value)\n"
        "END FUNCTION main\n");

    /* The migrated example: explicit functions keep the
       exact output the macro example printed. */
    expect_output(
        "PRIVATE FUNCTION sum(IMMUTABLE VALUE values: integer...) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN values.sum()\n"
        "END FUNCTION sum\n"
        "PRIVATE FUNCTION twice(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN value + value\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION doubled(IMMUTABLE VALUE value: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN twice(value)\n"
        "END FUNCTION doubled\n"
        "PRIVATE FUNCTION answer() RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 42\n"
        "END FUNCTION answer\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(sum(1, 2, 3, 4))\n"
        "\tprint(twice(21))\n"
        "\tprint(doubled(21))\n"
        "\tprint(answer())\n"
        "END FUNCTION main\n",
        "10\n42\n42\n42\n");

    /* The old keywords are ordinary identifiers, and an
       explicit generic still works beside them. */
    expect_output(
        "FROM std IMPORT typing\n"
        "PRIVATE GENERIC FUNCTION identity(IMMUTABLE VALUE value: T) WHERE T: typing::AnyType RETURNS IMMUTABLE VALUE T:\n"
        "\tRETURN value\n"
        "END FUNCTION identity\n"
        "PRIVATE FUNCTION template(IMMUTABLE VALUE macro: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN macro + 1\n"
        "END FUNCTION template\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE MACRO: integer = 40\n"
        "\tIMMUTABLE VALUE VARIABLE TEMPLATE: integer = template(MACRO)\n"
        "\tIMMUTABLE VALUE VARIABLE MACRO_RULES: integer = 1\n"
        "\tIMMUTABLE VALUE VARIABLE COMPTIME: integer = 0\n"
        "\tprint(identity OF integer(TEMPLATE + MACRO_RULES + COMPTIME))\n"
        "END FUNCTION main\n",
        "42\n");
}
