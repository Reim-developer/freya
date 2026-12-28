#include "unity.h"
#include "../test_util.h"

/* Regression: a structured COMMENT block before a top-level
   declaration carries DESCRIPTION, EXAMPLE, and RETURNS
   sections. The EXAMPLE statements are syntax- and
   type-checked in module scope and never executed. */

static void expect_comment_rejected(const char *source,
                                    const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status,
                                  result.diagnostics);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, needle),
        result.diagnostics);
}

void test_regression_174_structured_comment_blocks(void) {
    /* Valid block; the example print never runs, only main
       output appears. */
    expect_output(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Adds two integers.\n"
        "END DESCRIPTION\n"
        "EXAMPLE\n"
        "print(add(2, 3))\n"
        "END EXAMPLE\n"
        "RETURNS\n"
        "The sum.\n"
        "END RETURNS\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(a: integer, b: integer) "
        "RETURNS integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(add(1, 2))\n"
        "END FUNCTION main\n",
        "3\n");
    /* Sections are optional; DESCRIPTION alone is valid,
       and COMMENT stays an ordinary identifier elsewhere. */
    expect_output(
        "COMMENT\n"
        "DESCRIPTION\n"
        "The answer.\n"
        "END DESCRIPTION\n"
        "END COMMENT\n"
        "PRIVATE CONSTANT answer: integer = 42\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE COMMENT: integer = answer\n"
        "\tprint(COMMENT)\n"
        "END FUNCTION main\n",
        "42\n");
    /* Unclosed section. */
    expect_comment_rejected(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Adds.\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unclosed DESCRIPTION section");
    /* Unclosed block. */
    expect_comment_rejected(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Adds.\n"
        "END DESCRIPTION\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "unterminated COMMENT block");
    /* Example syntax error, reported inside the block. */
    expect_comment_rejected(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(add(2,)\n"
        "END EXAMPLE\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(a: integer, b: integer) "
        "RETURNS integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected an expression");
    /* Example type error is caught by the checker. */
    expect_comment_rejected(
        "COMMENT\n"
        "EXAMPLE\n"
        "print(add(\"x\", 3))\n"
        "END EXAMPLE\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION add(a: integer, b: integer) "
        "RETURNS integer:\n"
        "\tRETURN a + b\n"
        "END FUNCTION add\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "argument type mismatch");
    /* Duplicate and unknown sections. */
    expect_comment_rejected(
        "COMMENT\n"
        "DESCRIPTION\n"
        "One.\n"
        "END DESCRIPTION\n"
        "DESCRIPTION\n"
        "Two.\n"
        "END DESCRIPTION\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "duplicate DESCRIPTION section");
    expect_comment_rejected(
        "COMMENT\n"
        "NOTES\n"
        "Nope.\n"
        "END NOTES\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "expected DESCRIPTION, EXAMPLE, OUTPUT, RETURNS");
    /* A block must precede a declaration, not an import
       or the end of the file. */
    expect_comment_rejected(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Orphan.\n"
        "END DESCRIPTION\n"
        "END COMMENT\n"
        "IMPORT std::math FROM std AS math\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n",
        "must precede a declaration");
    expect_comment_rejected(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n"
        "COMMENT\n"
        "DESCRIPTION\n"
        "Orphan.\n"
        "END DESCRIPTION\n"
        "END COMMENT\n",
        "must precede a declaration");
}
