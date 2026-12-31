#include "unity.h"
#include "../test_util.h"

/* Regression: the conditional expression is CHOOSE value
   WHEN condition OTHERWISE other. Only the selected branch
   evaluates, both branches must have the same type, the
   condition must be boolean, and a nested conditional
   groups in parentheses. The old cond ? a : b form is a
   plain error with no migration hint. */

static void expect_conditional_rejected(const char *source,
                                        const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
    TEST_ASSERT_NULL(strstr(result.diagnostics, "instead"));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "was removed"));
}

void test_regression_173_choose_when_otherwise(void) {
    expect_output(
        "PRIVATE FUNCTION bump(MUTABLE VALUE state: "
        "SHARED ARRAY OF integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tBIND state AT 0 + 1 TO state AT 0\n"
        "\tRETURN state AT 0\n"
        "END FUNCTION bump\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE \"big\" WHEN 3 GREATER THAN 2 "
        "OTHERWISE \"small\")\n"
        "\tprint(CHOOSE \"big\" WHEN 1 GREATER THAN 2 "
        "OTHERWISE \"small\")\n"
        "\tprint(CHOOSE 1 / 0 WHEN FALSE OTHERWISE 42)\n"
        "\tMUTABLE VALUE VARIABLE state: SHARED ARRAY OF integer = "
        "ARRAY 0 END AS SHARED ARRAY OF integer\n"
        "\tprint(CHOOSE bump(state) WHEN TRUE OTHERWISE "
        "bump(state))\n"
        "\tprint(CHOOSE bump(state) WHEN FALSE OTHERWISE "
        "bump(state))\n"
        "\tprint(state AT 0)\n"
        "\tprint(CHOOSE 1 WHEN TRUE OTHERWISE (CHOOSE 2 "
        "WHEN TRUE OTHERWISE 3))\n"
        "\tprint(CHOOSE (CHOOSE \"a\" WHEN 3 LESS THAN 4 "
        "OTHERWISE \"b\") WHEN 1 LESS THAN 2 OTHERWISE "
        "\"c\")\n"
        "\tIMMUTABLE VALUE VARIABLE picked: integer = CHOOSE 10 WHEN FALSE "
        "OTHERWISE 20\n"
        "\tprint(picked + 1)\n"
        "\tprint((CHOOSE 5 WHEN TRUE OTHERWISE 6) + 1)\n"
        "\tIF CHOOSE TRUE WHEN 1 LESS THAN 2 OTHERWISE "
        "FALSE:\n"
        "\t\tprint(\"if\")\n"
        "\tEND\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF integer = ARRAY CHOOSE 1 "
        "WHEN TRUE OTHERWISE 2, 3 END\n"
        "\tprint(xs AT 0 + xs AT 1)\n"
        "\tprint(\"{CHOOSE \"a\" WHEN TRUE OTHERWISE "
        "\"b\"}\")\n"
        "END FUNCTION main\n",
        "big\nsmall\n42\n1\n2\n2\n1\na\n21\n6\nif\n4\na\n");
    /* Same type on both branches, boolean condition. */
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE 1 WHEN TRUE OTHERWISE \"x\")\n"
        "END FUNCTION main\n",
        "conditional branch type mismatch");
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE \"x\" WHEN FALSE OTHERWISE 1)\n"
        "END FUNCTION main\n",
        "conditional branch type mismatch");
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE 2 WHEN 1 OTHERWISE 3)\n"
        "END FUNCTION main\n",
        "conditional condition must be boolean");
    /* Nested without parentheses is a plain error. */
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE 1 WHEN TRUE OTHERWISE CHOOSE 2 "
        "WHEN TRUE OTHERWISE 3)\n"
        "END FUNCTION main\n",
        "expected an expression, found CHOOSE");
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE CHOOSE 1 WHEN TRUE OTHERWISE 2 "
        "WHEN TRUE OTHERWISE 3)\n"
        "END FUNCTION main\n",
        "expected an expression, found CHOOSE");
    /* Missing WHEN or OTHERWISE is a plain error. */
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE 1 OTHERWISE 2)\n"
        "END FUNCTION main\n",
        "'WHEN' in the conditional expression");
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(CHOOSE 1 WHEN TRUE 2)\n"
        "END FUNCTION main\n",
        "'OTHERWISE' in the conditional expression");
    /* The old form is a plain error, no migration hint. */
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(TRUE ? 1 : 2)\n"
        "END FUNCTION main\n",
        "found '?'");
    expect_conditional_rejected(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = TRUE ? 1 : 2\n"
        "\tprint(x)\n"
        "END FUNCTION main\n",
        "found '?'");
}
