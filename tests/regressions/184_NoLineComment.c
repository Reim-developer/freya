#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: there is no line comment. Two slashes are two
   division tokens, so a line comment is a plain parse error
   wherever it stands, with no migration hint. Division, the
   DIV floor-division word, a URL inside a string, a block
   comment, and a structured COMMENT block before a test
   block all keep working. */

void test_regression_184_no_line_comment(void) {
    RunResult result = run_source(
        "// a note\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "error["));
    TEST_ASSERT_NULL(strstr(result.diagnostics, "COMMENT"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1) // a note\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);

    result = run_source(
        "COMMENT\n"
        "DESCRIPTION\n"
        "Division and floor division.\n"
        "END DESCRIPTION\n"
        "END COMMENT\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\t/* an internal note */\n"
        "\tprint(7 / 2)\n"
        "\tprint(7 DIV 2)\n"
        "\tprint(\"https://example.com/\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("3\n3\nhttps://example.com/\n",
                             result.output);

    result = run_source(
        "COMMENT\n"
        "DESCRIPTION\n"
        "A documented test block.\n"
        "END DESCRIPTION\n"
        "END COMMENT\n"
        "TEST \"arithmetic\":\n"
        "\tassert_eq(1 + 1, 2)\n"
        "END\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
}
