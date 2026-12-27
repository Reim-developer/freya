#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void test_codepoint_semantics(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable s: string = \"h\xc3\xa9llo\xf0\x9f\x98\x80\"\n"
        "\tprint(len(s))\n"
        "\tprint(s.byte_len())\n"
        "\tprint(s[1])\n"
        "\tprint(s[5])\n"
        "\tprint(s[1..3])\n"
        "\tprint(s[..2])\n"
        "\tfor c: character in s:\n"
        "\t\tprint(c)\n"
        "\tend\n"
        "\tprint(s.characters()[5])\n"
        "\tprint(s.bytes()[1])\n"
        "\tprint(s.byte_at(0))\n"
        "end\n",
        "6\n10\n\xc3\xa9\n\xf0\x9f\x98\x80\n\xc3\xa9l\nh\xc3\xa9\n"
        "h\n\xc3\xa9\nl\nl\no\n\xf0\x9f\x98\x80\n"
        "\xf0\x9f\x98\x80\n195\n104\n");
    expect_error("private function main() returns void:\n"
                 "\tprint(\"h\xc3\xa9\"[2])\nend\n",
                 "string index 2 is out of bounds for length 2");
    expect_error("private function main() returns void:\n"
                 "\tprint(\"hi\".byte_at(2))\nend\n",
                 "byte index 2 is out of bounds");
}

static void test_character_type(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tvariable a: character = 'a'\n"
        "\tprint(a)\n"
        "\tprint('\\u{1F600}')\n"
        "\tprint(integer(a))\n"
        "\tprint(character(233))\n"
        "\tprint('a' < 'b')\n"
        "\tprint('a' == 'a')\n"
        "\tprint(\"x\" + 'y' + \"z\")\n"
        "\tprint('y' in \"xyz\")\n"
        "\tmutable variable s: string = \"ab\"\n"
        "\ts += 'c'\n"
        "\tprint(s)\n"
        "\tmatch 'q':\n"
        "\t\tcase 'q':\n"
        "\t\t\tprint(\"matched\")\n"
        "\t\tend\n"
        "\t\tcase _:\n"
        "\t\t\tprint(\"other\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "a\n\xf0\x9f\x98\x80\n97\n\xc3\xa9\ntrue\ntrue\nxyz\n"
        "true\nabc\nmatched\n");
    expect_error("private function main() returns void:\n\tprint('ab')\nend\n",
                 "exactly one character");
    expect_error("private function main() returns void:\n\tprint('')\nend\n",
                 "empty character literal");
    expect_error("private function main() returns void:\n"
                 "\tprint('\\u{D800}')\nend\n",
                 "surrogate");
    expect_error("private function main() returns void:\n"
                 "\tprint(\"\\u{110000}\")\nend\n",
                 "above U+10FFFF");
    expect_error("private function main() returns void:\n\tprint(character(-1))\nend\n",
                 "Unicode scalar");
    expect_error("private function main() returns void:\n"
                 "\tprint(character(55296))\nend\n",
                 "Unicode scalar");
}

static void test_invalid_utf8_explicit(void) {
    expect_output(
        "import std::strings from std as strings\n"
        "private function main() returns void:\n"
        "\tprint(strings::from_bytes([104, 195, 169])"
        ".value_or(\"bad\"))\n"
        "\tprint(strings::from_bytes([255]).is_failure())\n"
        "\tprint(strings::from_bytes([195]).is_failure())\n"
        "\tprint(strings::from_bytes([237, 160, 128]).is_failure())\n"
        "\tprint(strings::from_bytes([256]).is_failure())\n"
        "\tprint(strings::from_bytes([-1]).is_failure())\n"
        "\tprint(strings::from_bytes([]).value_or(\"bad\"))\n"
        "end\n",
        "h\xc3\xa9\ntrue\ntrue\ntrue\ntrue\ntrue\n\n");
}

static void test_string_methods_unicode(void) {
    expect_output(
        "private function main() returns void:\n"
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
        "private function main() returns void:\n"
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
    expect_error("private function main() returns void:\n"
                 "\tprint(\"{1:.2}\")\nend\n",
                 "format precision");
    expect_error("private function main() returns void:\n"
                 "\tprint(\"{1:1001}\")\nend\n",
                 "at most 1000");
}

static void test_adapters_over_string(void) {
    expect_output(
        "private function main() returns void:\n"
        "\tprint(\"a\xc3\xa9" "b\".count())\n"
        "\tprint(\"abc\".map(anonymous function (c: character) returns integer => integer(c)).sum())\n"
        "\tprint(\"h\xc3\xa9" "\".collect()[1])\n"
        "end\n",
        "3\n294\n\xc3\xa9\n");
}

static void test_full_unicode_case_mapping(void) {
    /* Full Default Case Conversion: length-changing mappings,
       final sigma, scripts beyond the old ASCII/Latin-1/Greek/
       Cyrillic tables, and no locale tailoring. */
    expect_output(
        "private function main() returns void:\n"
        "\tprint(\"stra\\u{DF}e\".upper())\n"
        "\tprint(\"\\u{130}I\\u{131}i\".lower())\n"
        "\tprint(\"\\u{130}I\\u{131}i\".upper())\n"
        "\tprint(\"\\u{39F}\\u{3A3} \\u{3A3}\\u{3A3} "
        "\\u{39F}\\u{3A3}\\u{391} \\u{3A3}\".lower())\n"
        "\tprint(\"\\u{FB00}\\u{1F0}\\u{149}\\u{587}"
        "\\u{390}\\u{1F88}\".upper())\n"
        "\tprint(\"\\u{1C5}\\u{1C4}\\u{1C6}\".lower())\n"
        "\tprint(\"\\u{1C5}\\u{1C4}\\u{1C6}\".upper())\n"
        "\tprint(\"\\u{13A0}\\u{AB70}\".lower())\n"
        "\tprint(\"\\u{13A0}\\u{AB70}\".upper())\n"
        "\tprint(\"\\u{FB00}\\u{DF}\".lower())\n"
        "\tprint(\"\\u{B5}\\u{212A}\\u{212B}\".upper())\n"
        "\tprint(\"\\u{B5}\\u{212A}\\u{212B}\".lower())\n"
        "\tprint(\"\".upper())\n"
        "\tprint(len(\"\".lower()))\n"
        "end\n",
        "STRASSE\n"
        "i\xcc\x87i\xc4\xb1i\n"
        "\xc4\xb0III\n"
        "\xce\xbf\xcf\x82 \xcf\x83\xcf\x82 "
        "\xce\xbf\xcf\x83\xce\xb1 \xcf\x83\n"
        "FFJ\xcc\x8c\xca\xbcN\xd4\xb5\xd5\x92"
        "\xce\x99\xcc\x88\xcc\x81\xe1\xbc\x88\xce\x99\n"
        "\xc7\x86\xc7\x86\xc7\x86\n"
        "\xc7\x84\xc7\x84\xc7\x84\n"
        "\xea\xad\xb0\xea\xad\xb0\n"
        "\xe1\x8e\xa0\xe1\x8e\xa0\n"
        "\xef\xac\x80\xc3\x9f\n"
        "\xce\x9c\xe2\x84\xaa\xe2\x84\xab\n"
        "\xc2\xb5k\xc3\xa5\n"
        "\n0\n");
}

static void test_trim_unicode_whitespace(void) {
    /* trim removes the whole White_Space set, U+0085 included,
       and nothing else: zero width space and BOM stay. */
    expect_output(
        "private function main() returns void:\n"
        "\tprint(len(\"\\u{85}hi\\u{85}\".trim()))\n"
        "\tprint(len(\"\\u{200B}hi\\u{200B}\".trim()))\n"
        "\tprint(len(\"\\u{FEFF}hi\".trim()))\n"
        "\tprint(\"\\u{A0}hi\\u{3000}\".trim())\n"
        "\tprint(\"\\u{2028}hi\\u{2029}\".trim())\n"
        "\tprint(\"\\u{2007}hi\\u{202F}\".trim())\n"
        "\tprint(len(\" \\t\\n\\r\\u{B}\\u{C}\".trim()))\n"
        "end\n",
        "2\n4\n3\nhi\nhi\nhi\n0\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_codepoint_semantics);
    RUN_TEST(test_character_type);
    RUN_TEST(test_invalid_utf8_explicit);
    RUN_TEST(test_string_methods_unicode);
    RUN_TEST(test_full_unicode_case_mapping);
    RUN_TEST(test_trim_unicode_whitespace);
    RUN_TEST(test_interpolation_format_specs);
    RUN_TEST(test_adapters_over_string);
    return UNITY_END();
}
