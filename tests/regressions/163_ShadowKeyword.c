#include "unity.h"
#include "../test_util.h"

/* Regression: shadowing a visible outer binding must be
   declared with the shadow keyword, in modifier order
   mutable, shadow, reference, variable. Every binding form
   is accepted with shadow, both error directions are
   rejected, same-scope redeclaration stays a duplicate,
   the initializer reads the outer binding, and scope exit
   restores it. On the previous surface the accepted
   program did not parse. */

void test_regression_163_shadow_keyword(void) {
    expect_output(
        "PRIVATE STRUCTURE Counter:\n"
        "\tPUBLIC FIELD n: integer\n"
        "END STRUCTURE Counter\n"
        "PRIVATE FUNCTION pair() RETURNS (integer, integer):\n"
        "\tRETURN (3, 4)\n"
        "END FUNCTION pair\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE count: integer = 1\n"
        "\tIF count GREATER THAN 0:\n"
        "\t\tSHADOW VARIABLE count: integer = count + 1\n"
        "\t\tprint(count)\n"
        "\tEND\n"
        "\tprint(count)\n"
        "\tMUTABLE VARIABLE total: integer = 10\n"
        "\tIF total GREATER THAN 0:\n"
        "\t\tMUTABLE SHADOW VARIABLE total: integer = total + 5\n"
        "\t\tBIND total + 1 TO total\n"
        "\t\tprint(total)\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tVARIABLE item: integer = 99\n"
        "\tFOR SHADOW item: integer IN ARRAY 1, 2 END:\n"
        "\t\tprint(item)\n"
        "\tEND\n"
        "\tprint(item)\n"
        "\tVARIABLE value: integer = 7\n"
        "\tVARIABLE outcome: Result OF integer AND string = Success(8)\n"
        "\tMATCH outcome:\n"
        "\t\tCASE Success(SHADOW value):\n"
        "\t\t\tprint(value)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tprint(value)\n"
        "\tVARIABLE q: integer = 0\n"
        "\tIF q EQUAL 0:\n"
        "\t\tVARIABLE (SHADOW q: integer, r: integer) = pair()\n"
        "\t\tprint(q + r)\n"
        "\tEND\n"
        "\tMUTABLE VARIABLE counter: Counter = NEW Counter(n: 5)\n"
        "\tIF counter.n GREATER THAN 0:\n"
        "\t\tSHADOW REFERENCE VARIABLE counter: Counter = counter\n"
        "\t\tBIND 6 TO counter.n\n"
        "\t\tprint(counter.n)\n"
        "\tEND\n"
        "\tprint(counter.n)\n"
        "\tVARIABLE width: integer = 2\n"
        "\tVARIABLE render: Function(integer) RETURNS integer = ANONYMOUS FUNCTION (SHADOW width: integer) RETURNS integer:\n"
        "\t\tRETURN width * 10\n"
        "\tEND\n"
        "\tprint(render(3))\n"
        "\tprint(width)\n"
        "END FUNCTION main\n",
        "2\n1\n16\n10\n1\n2\n99\n8\n7\n7\n6\n6\n30\n2\n");

    /* Macro-generated bindings are exempt: the writer did
       not type them. */
    expect_output(
        "PRIVATE TEMPLATE bump():\n"
        "\tVARIABLE total: integer = 100\n"
        "\tprint(total)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE total: integer = 1\n"
        "\tIF total GREATER THAN 0:\n"
        "\t\tbump!()\n"
        "\tEND\n"
        "\tprint(total)\n"
        "END FUNCTION main\n",
        "100\n1\n");

    {
        /* Shadowing without shadow names the binding and the
           original declaration position. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE count: integer = 1\n"
            "\tIF count GREATER THAN 0:\n"
            "\t\tVARIABLE count: integer = 2\n"
            "\t\tprint(count)\n"
            "\tEND\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics,
                   "'count' shadows the binding declared at "
                   "line 2"),
            result.diagnostics);
    }
    {
        /* Shadow without shadowing anything is an error. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tSHADOW VARIABLE count: integer = 1\n"
            "\tprint(count)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "does not shadow"),
            result.diagnostics);
    }
    {
        /* Same-scope redeclaration is a duplicate even with
           shadow. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE count: integer = 1\n"
            "\tSHADOW VARIABLE count: integer = 2\n"
            "\tprint(count)\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "already declared"),
            result.diagnostics);
    }
    {
        /* A loop variable and a pattern binding shadow only
           with the keyword. */
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE item: integer = 1\n"
            "\tFOR item: integer IN ARRAY 1 END:\n"
            "\t\tprint(item)\n"
            "\tEND\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
    }
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tVARIABLE value: integer = 1\n"
            "\tVARIABLE outcome: Result OF integer AND string = Success(2)\n"
            "\tMATCH outcome:\n"
            "\t\tCASE Success(value):\n"
            "\t\t\tprint(value)\n"
            "\t\tEND\n"
            "\t\tCASE Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tEND\n"
            "\tEND\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
    }
}
