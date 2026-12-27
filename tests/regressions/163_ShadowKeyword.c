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
        "private structure Counter:\n"
        "\tpublic field n: integer\n"
        "end\n"
        "private function pair() returns (integer, integer):\n"
        "\treturn (3, 4)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable count: integer = 1\n"
        "\tif count > 0:\n"
        "\t\tshadow variable count: integer = count + 1\n"
        "\t\tprint(count)\n"
        "\tend\n"
        "\tprint(count)\n"
        "\tmutable variable total: integer = 10\n"
        "\tif total > 0:\n"
        "\t\tmutable shadow variable total: integer = total + 5\n"
        "\t\ttotal += 1\n"
        "\t\tprint(total)\n"
        "\tend\n"
        "\tprint(total)\n"
        "\tvariable item: integer = 99\n"
        "\tfor shadow item: integer in [1, 2]:\n"
        "\t\tprint(item)\n"
        "\tend\n"
        "\tprint(item)\n"
        "\tvariable value: integer = 7\n"
        "\tvariable outcome: Result<integer, string> = Success(8)\n"
        "\tmatch outcome:\n"
        "\t\tcase Success(shadow value):\n"
        "\t\t\tprint(value)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tprint(value)\n"
        "\tvariable q: integer = 0\n"
        "\tif q == 0:\n"
        "\t\tvariable (shadow q: integer, r: integer) = pair()\n"
        "\t\tprint(q + r)\n"
        "\tend\n"
        "\tmutable variable counter: Counter = new Counter(n: 5)\n"
        "\tif counter.n > 0:\n"
        "\t\tshadow reference variable counter: Counter = counter\n"
        "\t\tcounter.n = 6\n"
        "\t\tprint(counter.n)\n"
        "\tend\n"
        "\tprint(counter.n)\n"
        "\tvariable width: integer = 2\n"
        "\tvariable render: Function(integer) returns integer ="
        " anonymous function (shadow width: integer)"
        " returns integer:\n"
        "\t\treturn width * 10\n"
        "\tend\n"
        "\tprint(render(3))\n"
        "\tprint(width)\n"
        "end\n",
        "2\n1\n16\n10\n1\n2\n99\n8\n7\n7\n6\n6\n30\n2\n");

    /* Macro-generated bindings are exempt: the writer did
       not type them. */
    expect_output(
        "private template bump():\n"
        "\tvariable total: integer = 100\n"
        "\tprint(total)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable total: integer = 1\n"
        "\tif total > 0:\n"
        "\t\tbump!()\n"
        "\tend\n"
        "\tprint(total)\n"
        "end\n",
        "100\n1\n");

    {
        /* Shadowing without shadow names the binding and the
           original declaration position. */
        RunResult result = run_source(
            "private function main() returns void:\n"
            "\tvariable count: integer = 1\n"
            "\tif count > 0:\n"
            "\t\tvariable count: integer = 2\n"
            "\t\tprint(count)\n"
            "\tend\n"
            "end\n");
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
            "private function main() returns void:\n"
            "\tshadow variable count: integer = 1\n"
            "\tprint(count)\n"
            "end\n");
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
            "private function main() returns void:\n"
            "\tvariable count: integer = 1\n"
            "\tshadow variable count: integer = 2\n"
            "\tprint(count)\n"
            "end\n");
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
            "private function main() returns void:\n"
            "\tvariable item: integer = 1\n"
            "\tfor item: integer in [1]:\n"
            "\t\tprint(item)\n"
            "\tend\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
    }
    {
        RunResult result = run_source(
            "private function main() returns void:\n"
            "\tvariable value: integer = 1\n"
            "\tvariable outcome: Result<integer, string> ="
            " Success(2)\n"
            "\tmatch outcome:\n"
            "\t\tcase Success(value):\n"
            "\t\t\tprint(value)\n"
            "\t\tend\n"
            "\t\tcase Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tend\n"
            "\tend\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "E0306"),
            result.diagnostics);
    }
}
