#include "../test_util.h"
#include "core/utf8.h"
#include "unity.h"

/* Regression: upper/lower were a hand table for ASCII,
   Latin-1, Greek, and Cyrillic only, one-to-one, so sharp s
   stayed sharp s, U+0130 lowercased to plain i, final sigma
   never took the final form, and scripts outside the table
   (Cherokee, Georgian, Armenian ligatures) did not map at
   all. trim missed U+0085 from the White_Space set.
   Diagnostic carets counted every codepoint as one column,
   so wide characters before a span shifted the caret left.
   Full Unicode case mapping, categories, and cell width are
   utf8proc-owned now; each case below fails on the old code. */
void test_regression_146_unicode_case_mapping(void) {
    RunResult result;
    size_t length = 0;
    char *mapped;

    /* Length-changing and context-sensitive mapping through
       the language surface. */
    expect_output(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(\"stra\\u{DF}e\".upper())\n"
        "\tprint(\"\\u{130}\".lower())\n"
        "\tprint(\"\\u{39F}\\u{3A3}\".lower())\n"
        "\tprint(len(\"\\u{85}x\\u{85}\".trim()))\n"
        "END FUNCTION main\n",
        "STRASSE\n"
        "i\xcc\x87\n"
        "\xce\xbf\xcf\x82\n"
        "1\n");

    /* Wide characters before the span: the caret sits under
       the span, two columns per wide codepoint: the tab
       expands to four columns and the four wide codepoints
       in the string literal count eight, so the caret lands
       under the n of nosuch instead of four columns early. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
	        "\tIMMUTABLE VALUE VARIABLE s: string = \"\xe4\xb8\xad\xe6\x96\x87\xe4\xb8\xad\xe6\x96\x87\" + nosuch\n"
        "\tprint(s)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics,
                 "|                                                       "
               "^^^^^^ not found in this scope"),
        result.diagnostics);

    /* Combining marks count zero columns: e plus U+0301
       before the span shifts the caret by one, not two. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
	        "\tIMMUTABLE VALUE VARIABLE s: string = \"e\xcc\x81\" + nosuch\n"
        "\tprint(s)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics,
                 "|                                                "
               "^^^^^^ not found in this scope"),
        result.diagnostics);

    /* The wrapper is total on hostile bytes: invalid UTF-8
       is copied verbatim, valid neighbors still map, and
       nothing crashes. Freya strings are always valid, so
       this pins the defined behavior at the C boundary. */
    mapped = freya_utf8_case_map("a\xff\xc3\x9f\x80z", 6, 1,
                                 &length);
    TEST_ASSERT_EQUAL_UINT(6, length);
    TEST_ASSERT_EQUAL_MEMORY("A\xffSS\x80Z", mapped, 6);
    free(mapped);
    mapped = freya_utf8_case_map("", 0, 0, &length);
    TEST_ASSERT_EQUAL_UINT(0, length);
    free(mapped);

    /* Whitespace categories and cell widths. */
    TEST_ASSERT_TRUE(freya_utf8_is_space(0x0085));
    TEST_ASSERT_TRUE(freya_utf8_is_space(0x3000));
    TEST_ASSERT_TRUE(freya_utf8_is_space(0x2028));
    TEST_ASSERT_FALSE(freya_utf8_is_space(0x200B));
    TEST_ASSERT_FALSE(freya_utf8_is_space(0xFEFF));
    TEST_ASSERT_EQUAL_INT(2, freya_utf8_char_width(0x4E2D));
    TEST_ASSERT_EQUAL_INT(2, freya_utf8_char_width(0x1F600));
    TEST_ASSERT_EQUAL_INT(0, freya_utf8_char_width(0x0301));
    TEST_ASSERT_EQUAL_INT(0, freya_utf8_char_width(0x200D));
    TEST_ASSERT_EQUAL_INT(1, freya_utf8_char_width(0x0061));
}
