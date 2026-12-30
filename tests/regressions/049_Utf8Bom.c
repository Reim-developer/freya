#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: a UTF-8 byte order mark at the start of a file
   was an unexpected-byte error, so a program saved by a Windows
   editor with its default encoding did not compile. The mark is
   skipped and columns count from after it. */
void test_regression_049_utf8_bom(void) {
    RunResult result = run_source(
        "\xef\xbb\xbf" "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(42)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
