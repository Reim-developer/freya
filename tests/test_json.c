#include "freya/value.h"
#include "test_util.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

static void expect_no_leak(const char *source, const char *expected) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status, result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(baseline, freya_runtime_live_objects(),
                                   "heap objects leaked");
}

static const char *SHOW =
    "FROM std IMPORT json\n"
    "PRIVATE FUNCTION show(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE void:\n"
    "\tMATCH json::parse(text):\n"
    "\t\tCASE Success(IMMUTABLE VALUE value):\n"
    "\t\t\tprint(json::stringify(value))\n"
    "\t\tEND\n"
    "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
    "\t\t\tprint(message)\n"
    "\t\tEND\n"
    "\tEND\n"
    "END FUNCTION show\n";

static void test_roundtrip(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tshow(\"{{\\\"name\\\": \\\"freya\\\", \\\"tags\\\": [1, 2.5, true, null]}\")\n"
             "\tshow(\"[[] , {{}, \\\"\\\", 0, -0, 1e3, -0.5E-2]\")\n"
             /* Duplicate keys: last value, first position. */
             "\tshow(\"{{\\\"b\\\": 1, \\\"a\\\": 2, \\\"b\\\": 3}\")\n"
             "\tshow(\"  true  \")\n"
             "END FUNCTION main\n",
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
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             /* JSON escapes: quote, slash, controls, \\u00e9, and a
                surrogate pair for U+1F600. Stringify emits the
                decoded UTF-8 raw and re-escapes controls. */
             "\tshow(\"\\\"a\\\\\\\"b\\\\/c\\\\n\\\\t\\\\u00e9\\\\ud83d\\\\ude00\\\"\")\n"
             "\tshow(\"\\\"\\\\u0001\\\\u001f\\\"\")\n"
             "\tshow(\"\\\"lone \\\\ud800\\\"\")\n"
             "\tshow(\"\\\"lone \\\\udc00\\\"\")\n"
             "\tshow(\"\\\"bad \\\\x\\\"\")\n"
             "\tshow(\"\\\"unterminated\")\n"
             "END FUNCTION main\n",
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
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tshow(EMPTY STRING)\n"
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
             "END FUNCTION main\n",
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
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE ok: string = \"[\" * 128 + \"]\" * 128\n"
             "\tMATCH json::parse(ok):\n"
             "\t\tCASE Success(IMMUTABLE VALUE value):\n"
             "\t\t\tprint(len(json::stringify(value)))\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "\tshow(\"[\" * 129 + \"]\" * 129)\n"
             "\tshow(\"[\" * 10000)\n"
             "END FUNCTION main\n",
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
        "FROM std IMPORT json\n"
        "PRIVATE FUNCTION load(IMMUTABLE VALUE text: string) RETURNS IMMUTABLE VALUE Result OF JsonValue AND string:\n"
        "\tIMMUTABLE VALUE VARIABLE value: JsonValue = json::parse(text) OTHERWISE ERROR\n"
        "\tRETURN Success(value)\n"
        "END FUNCTION load\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE value: JsonValue = JsonValue::Object(Map OF string TO JsonValue { \"x\": JsonValue::Array(ARRAY JsonValue::Number(1.5), JsonValue::Null, JsonValue::Boolean(TRUE), JsonValue::String(\"s\") END) })\n"
        "\tprint(json::stringify(value))\n"
        "\tMATCH value:\n"
        "\t\tCASE JsonValue::Object(IMMUTABLE VALUE fields):\n"
        "\t\t\tprint(len(fields))\n"
        "\t\t\tprint(json::stringify(fields AT \"x\"))\n"
        "\t\tEND\n"
        "\t\tCASE _:\n"
        "\t\t\tprint(\"other\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH load(\"[3]\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE parsed):\n"
        "\t\t\tprint(json::stringify(parsed))\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "\tMATCH load(\"no\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE parsed):\n"
        "\t\t\tprint(json::stringify(parsed))\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n",
        "{\"x\":[1.5,null,true,\"s\"]}\n"
        "1\n"
        "[1.5,null,true,\"s\"]\n"
        "[3]\n"
        "invalid JSON at byte 0: invalid literal, expected a "
        "valid literal such as 'null'\n");
}

static void test_stringify_hostile_values(void) {
    /* Non-finite numbers are a runtime error, not a fake null. */
    expect_error("FROM std IMPORT json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(json::stringify(JsonValue::Number(pow(10.0, 400.0))))\n"
    	"END FUNCTION main\n",
                 "non-finite JSON number");
    /* Hand-built nesting past the cap is a runtime error. */
    expect_error("FROM std IMPORT json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tMUTABLE VALUE VARIABLE value: JsonValue = JsonValue::Null\n"
    	"\tMUTABLE VALUE VARIABLE i: integer = 0\n"
    	"\tWHILE i LESS THAN 200:\n"
    	"\t\tBIND JsonValue::Array(ARRAY value END) TO value\n"
    	"\t\tBIND i + 1 TO i\n"
    	"\tEND\n"
    	"\tprint(json::stringify(value))\n"
    	"END FUNCTION main\n",
                 "nested deeper than 128");
    /* JsonValue payloads are bare containers, so a shared map
       cycle converted into an object snapshots instead of
       forming a cyclic JSON value. */
    {
        size_t baseline = freya_runtime_live_objects();
        RunResult result = run_source(
            "FROM std IMPORT json\n"
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE fields: SHARED Map OF string TO JsonValue = Map OF string TO JsonValue {} AS SHARED Map OF string TO JsonValue\n"
            "\tfields.insert(\"self\", JsonValue::Object(fields AS Map OF string TO JsonValue))\n"
            "\tprint(json::stringify(JsonValue::Object(fields AS Map OF string TO JsonValue)))\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING("{\"self\":{}}\n", result.output);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(
            baseline, freya_runtime_live_objects(),
            "shared JSON snapshot leaked");
    }
}

static void test_number_precision_is_float(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             /* Numbers are float: above 2^53 precision is lost,
                explicitly. */
             "\tshow(\"9007199254740993\")\n"
             "\tshow(\"0.1\")\n"
             "END FUNCTION main\n",
             SHOW);
    expect_output(source, "9007199254740992\n0.1\n");
}

static void test_type_errors(void) {
    expect_error("FROM std IMPORT json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(json::parse(1))\n"
    	"END FUNCTION main\n",
                 "argument type mismatch");
    expect_error("FROM std IMPORT json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(json::stringify(\"x\"))\n"
    	"END FUNCTION main\n",
                 "argument type mismatch");
    expect_error("FROM std IMPORT json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE value: JsonValue = JsonValue::Number(\"x\")\n"
    	"\tprint(json::stringify(value))\n"
    	"END FUNCTION main\n",
                 "expected float, found string");
    expect_error("PRIVATE ENUMERATION JsonValue:\n"
    	"\tMine\n"
    	"END ENUMERATION JsonValue\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1)\n"
    	"END FUNCTION main\n",
                 "reserved");
    expect_error("FROM std IMPORT json\n"
    	"PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tIMMUTABLE VALUE VARIABLE value: JsonValue OF integer = JsonValue::Null\n"
    	"\tprint(json::stringify(value))\n"
    	"END FUNCTION main\n",
                 "is not generic");
}

static void test_hostile_inputs(void) {
    char source[8192];
    snprintf(source, sizeof source,
             "%sPRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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
             "END FUNCTION main\n",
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
