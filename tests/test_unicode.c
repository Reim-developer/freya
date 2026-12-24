#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_output(const char *source, const char *expected) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

static void expect_error(const char *source, const char *needle) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void test_codepoint_semantics(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar s: string = \"h\xc3\xa9llo\xf0\x9f\x98\x80\"\n"
        "\tprint(len(s))\n"
        "\tprint(s.byte_len())\n"
        "\tprint(s[1])\n"
        "\tprint(s[5])\n"
        "\tprint(s[1..3])\n"
        "\tprint(s[..2])\n"
        "\tfor c: char in s:\n"
        "\t\tprint(c)\n"
        "\tend\n"
        "\tprint(s.chars()[5])\n"
        "\tprint(s.bytes()[1])\n"
        "\tprint(s.byte_at(0))\n"
        "end\n",
        "6\n10\n\xc3\xa9\n\xf0\x9f\x98\x80\n\xc3\xa9l\nh\xc3\xa9\n"
        "h\n\xc3\xa9\nl\nl\no\n\xf0\x9f\x98\x80\n"
        "\xf0\x9f\x98\x80\n195\n104\n");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"h\xc3\xa9\"[2])\nend\n",
                 "string index 2 is out of bounds for length 2");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"hi\".byte_at(2))\nend\n",
                 "byte index 2 is out of bounds");
}

static void test_char_type(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tvar a: char = 'a'\n"
        "\tprint(a)\n"
        "\tprint('\\u{1F600}')\n"
        "\tprint(int(a))\n"
        "\tprint(char(233))\n"
        "\tprint('a' < 'b')\n"
        "\tprint('a' == 'a')\n"
        "\tprint(\"x\" + 'y' + \"z\")\n"
        "\tprint('y' in \"xyz\")\n"
        "\tmutable var s: string = \"ab\"\n"
        "\ts += 'c'\n"
        "\tprint(s)\n"
        "\tmatch 'q':\n"
        "\t\t'q':\n"
        "\t\t\tprint(\"matched\")\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\tprint(\"other\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "a\n\xf0\x9f\x98\x80\n97\n\xc3\xa9\ntrue\ntrue\nxyz\n"
        "true\nabc\nmatched\n");
    expect_error("private function main() -> void:\n\tprint('ab')\nend\n",
                 "exactly one character");
    expect_error("private function main() -> void:\n\tprint('')\nend\n",
                 "empty char literal");
    expect_error("private function main() -> void:\n"
                 "\tprint('\\u{D800}')\nend\n",
                 "surrogate");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"\\u{110000}\")\nend\n",
                 "above U+10FFFF");
    expect_error("private function main() -> void:\n\tprint(char(-1))\nend\n",
                 "Unicode scalar");
    expect_error("private function main() -> void:\n"
                 "\tprint(char(55296))\nend\n",
                 "Unicode scalar");
}

static void test_invalid_utf8_explicit(void) {
    expect_output(
        "import std::strings from std as strings\n"
        "private function main() -> void:\n"
        "\tprint(strings::from_bytes([104, 195, 169])"
        ".unwrap_or(\"bad\"))\n"
        "\tprint(strings::from_bytes([255]).is_err())\n"
        "\tprint(strings::from_bytes([195]).is_err())\n"
        "\tprint(strings::from_bytes([237, 160, 128]).is_err())\n"
        "\tprint(strings::from_bytes([256]).is_err())\n"
        "\tprint(strings::from_bytes([-1]).is_err())\n"
        "\tprint(strings::from_bytes([]).unwrap_or(\"bad\"))\n"
        "end\n",
        "h\xc3\xa9\ntrue\ntrue\ntrue\ntrue\ntrue\n\n");
}

static void test_string_methods_unicode(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tprint(\"a\xc3\xa9" "b\".split(\"\")[1])\n"
        "\tprint(len(\"\".split(\"\")))\n"
        "\tprint(\"x\xc3\xa9y\xc3\xa9z\".split(\"\xc3\xa9\")[1])\n"
        "\tprint(\"\xce\xb1\xce\xb2\xce\xb3\".upper())\n"
        "\tprint(\"\xd0\x9f\xd0\xa0\xd0\x98\xd0\x92\xd0\x95\xd0\xa2\""
        ".lower())\n"
        "\tprint(\"\xc2\xa0hi\xe3\x80\x80\".trim())\n"
        "\tprint(\"caf\xc3\xa9" "\".contains(\"\xc3\xa9" "\"))\n"
        "\tprint(\"caf\xc3\xa9" "\".replace(\"\xc3\xa9" "\", \"e\"))\n"
        "end\n",
        "\xc3\xa9\n0\ny\n"
        "\xce\x91\xce\x92\xce\x93\n"
        "\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82\n"
        "hi\ntrue\ncafe\n");
}

static void test_interpolation_format_specs(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tprint(\"{42:5}|\")\n"
        "\tprint(\"{3.14159:.2}\")\n"
        "\tprint(\"{3.14159:8.2}|\")\n"
		"\tprint(\"{\"h\xc3\xa9llo\":.2}\")\n"
		"\tprint(\"{\"ab\":5}|\")\n"
        "\tprint(\"{true:6}|\")\n"
        "\tprint(\"{'x':3}|\")\n"
        "end\n",
        "   42|\n3.14\n    3.14|\nh\xc3\xa9\n   ab|\n  true|\n"
        "  x|\n");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"{1:.2}\")\nend\n",
                 "format precision");
    expect_error("private function main() -> void:\n"
                 "\tprint(\"{1:1001}\")\nend\n",
                 "at most 1000");
}

static void test_adapters_over_string(void) {
    expect_output(
        "private function main() -> void:\n"
        "\tprint(\"a\xc3\xa9" "b\".count())\n"
        "\tprint(\"abc\".map(anonymous function (c: char) -> int => int(c)).sum())\n"
        "\tprint(\"h\xc3\xa9" "\".collect()[1])\n"
        "end\n",
        "3\n294\n\xc3\xa9\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_codepoint_semantics);
    RUN_TEST(test_char_type);
    RUN_TEST(test_invalid_utf8_explicit);
    RUN_TEST(test_string_methods_unicode);
    RUN_TEST(test_interpolation_format_specs);
    RUN_TEST(test_adapters_over_string);
    return UNITY_END();
}
