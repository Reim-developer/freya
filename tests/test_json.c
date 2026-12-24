#include "freya/value.h"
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
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(result.diagnostics, needle),
                                 result.diagnostics);
}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *SHOW =
    "import std::json from std as json\n"
    "private function show(text: string) -> void:\n"
    "\tmatch json::parse(text):\n"
    "\t\tOk(value):\n"
    "\t\t\tprint(json::stringify(value))\n"
    "\t\tend\n"
    "\t\tErr(message):\n"
    "\t\t\tprint(message)\n"
    "\t\tend\n"
    "\tend\n"
    "end\n";

static void test_roundtrip(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             "\tshow(\"{{\\\"name\\\": \\\"freya\\\", \\\"tags\\\": "
             "[1, 2.5, true, null]}\")\n"
             "\tshow(\"[[] , {{}, \\\"\\\", 0, -0, 1e3, "
             "-0.5E-2]\")\n"
             /* Duplicate keys: last value, first position. */
             "\tshow(\"{{\\\"b\\\": 1, \\\"a\\\": 2, \\\"b\\\": 3}\")\n"
             "\tshow(\"  true  \")\n"
             "end\n",
             SHOW);
    expect_no_leak(source,
                   "{\"name\":\"freya\",\"tags\":[1,2.5,true,null]}\n"
                   "[[],{},\"\",0,-0,1000,-0.005]\n"
                   "{\"b\":3,\"a\":2}\n"
                   "true\n");
}

static void test_string_escapes_and_unicode(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             /* JSON escapes: quote, slash, controls, \\u00e9, and a
                surrogate pair for U+1F600. Stringify emits the
                decoded UTF-8 raw and re-escapes controls. */
             "\tshow(\"\\\"a\\\\\\\"b\\\\/c\\\\n\\\\t"
             "\\\\u00e9\\\\ud83d\\\\ude00\\\"\")\n"
             "\tshow(\"\\\"\\\\u0001\\\\u001f\\\"\")\n"
             "\tshow(\"\\\"lone \\\\ud800\\\"\")\n"
             "\tshow(\"\\\"lone \\\\udc00\\\"\")\n"
             "\tshow(\"\\\"bad \\\\x\\\"\")\n"
             "\tshow(\"\\\"unterminated\")\n"
             "end\n",
             SHOW);
    expect_no_leak(source,
                   "\"a\\\"b/c\\n\\t\xc3\xa9\xf0\x9f\x98\x80\"\n"
                   "\"\\u0001\\u001F\"\n"
                   "invalid JSON at byte 12: no low surrogate "
                   "in string\n"
                   "invalid JSON at byte 6: invalid high "
                   "surrogate in string\n"
                   "invalid JSON at byte 6: invalid escaped "
                   "character in string\n"
                   "invalid JSON at byte 13: unexpected end "
                   "of data\n");
}

static void test_invalid_inputs(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             "\tshow(\"\")\n"
             "\tshow(\"[1, 2,]\")\n"
             "\tshow(\"{{\\\"a\\\": 1,}\")\n"
             "\tshow(\"{{\\\"a\\\" 1}\")\n"
             "\tshow(\"{{\\\"a\\\": }\")\n"
             "\tshow(\"[1] extra\")\n"
             "\tshow(\"01\")\n"
             "\tshow(\"1.\")\n"
             "\tshow(\".5\")\n"
             "\tshow(\"+1\")\n"
             "\tshow(\"1e\")\n"
             "\tshow(\"1e999\")\n"
             "\tshow(\"tru\")\n"
             "\tshow(\"nulL\")\n"
             /* A literal tab inside a JSON string is a control
                character and must be escaped. */
             "\tshow(\"\\\"a\\tb\\\"\")\n"
             "end\n",
             SHOW);
    expect_no_leak(source,
                   "invalid JSON at byte 0: unexpected end of JSON "
                   "input\n"
                   "invalid JSON at byte 5: trailing comma "
                   "is not allowed\n"
                   "invalid JSON at byte 7: trailing comma "
                   "is not allowed\n"
                   "invalid JSON at byte 5: unexpected character, "
                   "expected a colon after object key\n"
                   "invalid JSON at byte 6: unexpected character, "
                   "expected a valid JSON value\n"
                   "invalid JSON at byte 4: trailing characters "
                   "after the JSON value\n"
                   "invalid JSON at byte 0: number with leading "
                   "zero is not allowed\n"
                   "invalid JSON at byte 2: unexpected end "
                   "of data\n"
                   "invalid JSON at byte 0: unexpected character, "
                   "expected a valid root value\n"
                   "invalid JSON at byte 0: unexpected character, "
                   "expected a valid root value\n"
                   "invalid JSON at byte 2: unexpected end "
                   "of data\n"
                   "invalid JSON at byte 0: number is out of "
                   "float range\n"
                   "invalid JSON at byte 3: unexpected end "
                   "of data\n"
                   "invalid JSON at byte 0: invalid literal, "
                   "expected a valid literal such as 'null'\n"
                   "invalid JSON at byte 2: unexpected control "
                   "character in string\n");
}

static void test_depth_cap(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             "\tvar ok: string = \"[\" * 128 + \"]\" * 128\n"
             "\tmatch json::parse(ok):\n"
             "\t\tOk(value):\n"
             "\t\t\tprint(len(json::stringify(value)))\n"
             "\t\tend\n"
             "\t\tErr(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tend\n"
             "\tend\n"
             "\tshow(\"[\" * 129 + \"]\" * 129)\n"
             "\tshow(\"[\" * 10000)\n"
             "end\n",
             SHOW);
    expect_no_leak(source,
                   "256\n"
                   "invalid JSON at byte 128: JSON nesting is "
                   "deeper than 128\n"
                   "invalid JSON at byte 128: JSON nesting is "
                   "deeper than 128\n");
}

static void test_construct_match_and_propagate(void) {
    expect_no_leak(
        "import std::json from std as json\n"
        "private function load(text: string) -> Result<JsonValue, string>:\n"
        "\tvar value: JsonValue = json::parse(text)?\n"
        "\treturn Ok(value)\n"
        "end\n"
        "private function main() -> void:\n"
        "\tvar value: JsonValue = JsonValue::Object("
        "Map<string, JsonValue> { \"x\": JsonValue::Array("
        "[JsonValue::Number(1.5), JsonValue::Null, "
        "JsonValue::Bool(true), JsonValue::String(\"s\")]) })\n"
        "\tprint(json::stringify(value))\n"
        "\tmatch value:\n"
        "\t\tJsonValue::Object(fields):\n"
        "\t\t\tprint(len(fields))\n"
        "\t\t\tprint(json::stringify(fields[\"x\"]))\n"
        "\t\tend\n"
        "\t\t_:\n"
        "\t\t\tprint(\"other\")\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch load(\"[3]\"):\n"
        "\t\tOk(parsed):\n"
        "\t\t\tprint(json::stringify(parsed))\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "\tmatch load(\"no\"):\n"
        "\t\tOk(parsed):\n"
        "\t\t\tprint(json::stringify(parsed))\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n",
        "{\"x\":[1.5,null,true,\"s\"]}\n"
        "1\n"
        "[1.5,null,true,\"s\"]\n"
        "[3]\n"
        "invalid JSON at byte 0: invalid literal, expected a "
        "valid literal such as 'null'\n");
}

static void test_stringify_hostile_values(void) {
    /* Non-finite numbers are a runtime error, not a fake null. */
    expect_error("import std::json from std as json\n"
"private function main() -> void:\n"
                 "\tprint(json::stringify("
                 "JsonValue::Number(pow(10.0, 400.0))))\n"
                 "end\n",
                 "non-finite JSON number");
    /* Hand-built nesting past the cap is a runtime error. */
    expect_error("import std::json from std as json\n"
"private function main() -> void:\n"
                 "\tmutable var value: JsonValue = JsonValue::Null\n"
                 "\tmutable var i: int = 0\n"
                 "\twhile i < 200:\n"
                 "\t\tvalue = JsonValue::Array([value])\n"
                 "\t\ti += 1\n"
                 "\tend\n"
                 "\tprint(json::stringify(value))\n"
                 "end\n",
                 "nested deeper than 128");
    /* A cyclic object hits the same cap instead of looping. */
    {
        size_t baseline = freya_runtime_live_objects();
        RunResult result = run_source(
            "import std::json from std as json\n"
            "private function main() -> void:\n"
            "\tmutable var fields: Map<string, JsonValue> = "
            "Map<string, JsonValue> {}\n"
            "\tfields.insert(\"self\", JsonValue::Object(fields))\n"
            "\tprint(json::stringify("
            "JsonValue::Object(fields)))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT(1, result.status);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "nested deeper than 128"),
            result.diagnostics);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "cyclic JSON value leaked");
    }
}

static void test_number_precision_is_float(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             /* Numbers are float: above 2^53 precision is lost,
                explicitly. */
             "\tshow(\"9007199254740993\")\n"
             "\tshow(\"0.1\")\n"
             "end\n",
             SHOW);
    expect_output(source, "9007199254740992\n0.1\n");
}

static void test_type_errors(void) {
    expect_error("import std::json from std as json\n"
"private function main() -> void:\n"
                 "\tprint(json::parse(1))\n"
                 "end\n",
                 "argument type mismatch");
    expect_error("import std::json from std as json\n"
"private function main() -> void:\n"
                 "\tprint(json::stringify(\"x\"))\n"
                 "end\n",
                 "argument type mismatch");
    expect_error("import std::json from std as json\n"
"private function main() -> void:\n"
                 "\tvar value: JsonValue = "
                 "JsonValue::Number(\"x\")\n"
                 "\tprint(json::stringify(value))\n"
                 "end\n",
                 "expected float, found string");
    expect_error("private enum JsonValue:\n"
                 "\tMine\n"
                 "end\n"
                 "private function main() -> void:\n"
                 "\tprint(1)\n"
                 "end\n",
                 "reserved");
    expect_error("import std::json from std as json\n"
"private function main() -> void:\n"
                 "\tvar value: JsonValue<int> = JsonValue::Null\n"
                 "\tprint(json::stringify(value))\n"
                 "end\n",
                 "is not generic");
}

static void test_hostile_inputs(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%s"
             "private function main() -> void:\n"
             /* Escaped and literal spellings of one key collide:
                last value, first position. */
             "\tshow(\"{{\\\"\\\\u0061\\\": 1, \\\"a\\\": 2, "
             "\\\"\\\\u0061\\\": 3}\")\n"
             /* Deep objects hit the same cap as deep arrays. */
             "\tshow(\"{{\\\"a\\\":\" * 129 + \"1\" + \"}\" * 129)\n"
             /* A syntax error before the depth cap wins over it. */
             "\tshow(\"[,\" + \"[\" * 200)\n"
             /* Exponent overflow and underflow. */
             "\tshow(\"-1e999\")\n"
             "\tshow(\"1e-999\")\n"
             /* Every C0 control, escaped, round-trips escaped. */
             "\tshow(\"\\\"\\\\u0000\\\\u0001\\\\u001f\\\"\")\n"
             /* Embedded NUL in a key and value. */
             "\tshow(\"{{\\\"a\\\\u0000b\\\": \\\"c\\\\u0000d\\\"}\")\n"
             "end\n",
             SHOW);
    expect_no_leak(source,
                   "{\"a\":3}\n"
                   "invalid JSON at byte 640: JSON nesting is "
                   "deeper than 128\n"
                   "invalid JSON at byte 1: unexpected character, "
                   "expected a valid JSON value\n"
                   "invalid JSON at byte 0: number is out of "
                   "float range\n"
                   "0\n"
                   "\"\\u0000\\u0001\\u001F\"\n"
                   "{\"a\\u0000b\":\"c\\u0000d\"}\n");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_roundtrip);
    RUN_TEST(test_string_escapes_and_unicode);
    RUN_TEST(test_invalid_inputs);
    RUN_TEST(test_depth_cap);
    RUN_TEST(test_construct_match_and_propagate);
    RUN_TEST(test_stringify_hostile_values);
    RUN_TEST(test_number_precision_is_float);
    RUN_TEST(test_type_errors);
    RUN_TEST(test_hostile_inputs);
    return UNITY_END();
}
