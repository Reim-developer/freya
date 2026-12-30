#include "unity.h"
#include "../test_util.h"

/* Regression: the comment syntax is nested block comments
   plus structured COMMENT blocks; the old # comment, the
   line comment, and the // floor-division spelling are all
   gone. A block comment spanning a newline
   terminates the statement, nesting needs matching closers,
   and an unterminated block comment is a diagnostic, never a
   silently swallowed program tail. */
void test_regression_029_nested_block_comment(void) {
    RunResult result = run_source(
        "/* outer /* inner */ still comment */\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1) /* spans\n"
        "\ta line */ print(2)\n"
        "\tprint(3 /* no newline */ + 4)\n"
        "\tprint(-7 DIV 2) /* floor division */\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1\n2\n7\n-4\n", result.output);

    result = run_source("# old comment\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unexpected character '#'"));

    result = run_source("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\t/* outer /* inner */\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unterminated block comment"));
}
