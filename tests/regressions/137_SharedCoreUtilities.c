#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "core/fs_tree.h"
#include "core/util.h"
#include "unity.h"

/* Regression: path joining, whole-file reading, existence
   probes, hex coding, and percent decoding were copied per
   subsystem with drifting contracts (fs_tree's join always
   added a slash, the daemon percent decoder accepted
   "%+1" through strtol, lint's reader treated a read error
   as end of file). They now live in core/util.h with one
   contract each; this pins those contracts, including the
   edge spellings the copies disagreed on. */

static void expect_join(const char *left, const char *right,
                        const char *expected) {
    char *joined = freya_join_path(left, right);
    TEST_ASSERT_NOT_NULL(joined);
    TEST_ASSERT_EQUAL_STRING(expected, joined);
    free(joined);
}

static void expect_percent(const char *input,
                           const char *expected) {
    char *decoded = freya_percent_decode(input, strlen(input));
    TEST_ASSERT_NOT_NULL(decoded);
    TEST_ASSERT_EQUAL_STRING(expected, decoded);
    free(decoded);
}

void test_regression_137_shared_core_utilities(void) {
    const char *dir = "freya-regression-137";
    char *text;
    size_t length = 0;
    char hex[16];

    /* Joining is spelling, not normalization: exactly one
       separator, empty and root left pieces, trailing
       separators of either kind, and ".." untouched. */
    expect_join("", "name", "name");
    expect_join("dir", "name", "dir/name");
    expect_join("dir/", "name", "dir/name");
    expect_join("dir\\", "name", "dir\\name");
    expect_join("/", "name", "/name");
    expect_join("..", "name", "../name");
    expect_join("dir", "..", "dir/..");
    expect_join("dir", "", "dir/");
    expect_join("", "", "");

    /* Percent decoding: valid nonzero escapes decode,
       invalid hex, "%00", sign/space forms strtol used to
       accept, and a trailing '%' stay literal. */
    expect_percent("plain", "plain");
    expect_percent("a%20b%3Dc", "a b=c");
    expect_percent("%41%42", "AB");
    expect_percent("%zz", "%zz");
    expect_percent("%2g", "%2g");
    expect_percent("%00", "%00");
    expect_percent("%+1", "%+1");
    expect_percent("% 1", "% 1");
    expect_percent("tail%", "tail%");
    expect_percent("tail%4", "tail%4");
    expect_percent("", "");

    /* Hex: one table, both digit cases parse, others do
       not. */
    freya_hex_encode((const unsigned char *)"\x00\xab\xff", 3,
                     hex);
    TEST_ASSERT_EQUAL_STRING("00abff", hex);
    TEST_ASSERT_EQUAL_INT(0, freya_hex_digit_value('0'));
    TEST_ASSERT_EQUAL_INT(9, freya_hex_digit_value('9'));
    TEST_ASSERT_EQUAL_INT(10, freya_hex_digit_value('a'));
    TEST_ASSERT_EQUAL_INT(15, freya_hex_digit_value('F'));
    TEST_ASSERT_EQUAL_INT(-1, freya_hex_digit_value('g'));
    TEST_ASSERT_EQUAL_INT(-1, freya_hex_digit_value('%'));

    /* Existence probes keep their distinct meanings, and
       the whole-file reader returns bytes plus length with
       a terminator, NULL for a missing file. */
    freya_remove_tree(dir);
    TEST_ASSERT_TRUE(test_make_dir(dir));
    test_write_file_in(dir, "data.txt", "hello\nworld");
    TEST_ASSERT_TRUE(freya_path_exists(dir));
    TEST_ASSERT_FALSE(freya_file_is_regular(dir));
    TEST_ASSERT_TRUE(
        freya_file_is_regular("freya-regression-137/data.txt"));
    TEST_ASSERT_TRUE(
        freya_file_is_readable("freya-regression-137/data.txt"));
    TEST_ASSERT_FALSE(freya_path_exists(
        "freya-regression-137/missing.txt"));
    TEST_ASSERT_FALSE(freya_file_is_readable(
        "freya-regression-137/missing.txt"));
    text = freya_read_whole_file(
        "freya-regression-137/data.txt", &length);
    TEST_ASSERT_NOT_NULL(text);
    TEST_ASSERT_EQUAL_UINT(11, length);
    TEST_ASSERT_EQUAL_STRING("hello\nworld", text);
    free(text);
    text = freya_read_whole_file(
        "freya-regression-137/missing.txt", &length);
    TEST_ASSERT_NULL(text);
    freya_remove_tree(dir);
}
