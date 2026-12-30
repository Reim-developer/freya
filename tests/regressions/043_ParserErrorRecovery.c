#include "../test_util.h"
#include "unity.h"

/* Regression: the parser reported only the first syntax
   error in a file (failed suppressed every later diagnostic
   and the top-level loop broke), so fixing one error merely
   revealed the next. Recovery synchronizes to the next
   statement line, declaration member, or top-level item and
   reports independent errors in one run, without cascades
   from a single mistake. */
static int count_occurrences(const char *text, const char *needle) {
    int count = 0;
    const char *at = text;
    while ((at = strstr(at, needle)) != NULL) {
        count++;
        at += strlen(needle);
    }
    return count;
}

void test_regression_043_parser_error_recovery(void) {
    RunResult result = run_source(
        "PRIVATE STRUCTURE S:\n"
        "\tPUBLIC MUTABLE VALUE FIELD a integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD b: integer\n"
        "\tPUBLIC MUTABLE VALUE FIELD c boolean\n"
        "END STRUCTURE S\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = * 1\n"
        "\tIMMUTABLE VALUE VARIABLE y: integer = * 2\n"
        "END FUNCTION main\n"
        "PRIVATE FUNCTION broken( - GREATER THAN void:\n"
        "END FUNCTION broken\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    /* Two field errors, two statement errors, one parameter
       error: five independent diagnostics, no duplicates. */
    TEST_ASSERT_EQUAL_INT(
        2, count_occurrences(result.diagnostics,
                             "error[E0201]: expected ':' after the field name"));
    TEST_ASSERT_EQUAL_INT(
        2, count_occurrences(result.diagnostics,
                             "error[E0201]: expected an expression, found '*'"));
    TEST_ASSERT_EQUAL_INT(
        1, count_occurrences(result.diagnostics,
                             "error[E0201]: expected a parameter name"));

    /* One mistake, one diagnostic: the missing ':' does not
       cascade into the block or the closing 'end'. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIF TRUE\n"
        "\t\tprint(1)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_INT(
        1, count_occurrences(result.diagnostics, "error["));
}
