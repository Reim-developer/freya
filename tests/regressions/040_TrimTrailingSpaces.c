#include "unity.h"
#include "../test_util.h"

/* Regression: trim rescanned the whole string from the start
   for every trailing space, so space-padded input was quadratic
   (and the backward walk that replaced it must still stop at
   codepoint boundaries for multi-byte spaces). */
void test_regression_040_trim_trailing_spaces(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable padded: string = \"hi\"\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 20000:\n"
        "\t\tpadded = padded + \" \"\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(padded.trim())\n"
        "\tprint(\"\\u{00a0}yo\\u{3000}\\u{2003}\".trim())\n"
        "\tprint(\"   \".trim().byte_len())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hi\nyo\n0\n", result.output);
}
