#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: JSON string escaping must cover every C0
   control byte, not only quote, backslash, and the n/r/t
   controls: a raw 0x01, backspace, or form feed produces
   invalid JSON for strict parsers. All C0 controls escape,
   the named ones in short form and the rest as \u00XX,
   and the result round-trips through the std JSON parser
   back to the original string. */

void test_regression_124_json_string_control_escape(void) {
    RunResult result = run_source(
        "FROM std IMPORT json\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE raw: string = \"a\\u{1}b\\u{8}c\\u{c}d\\u{1f}e\\nf\\tg\\\"h\\\\i\"\n"
        "\tIMMUTABLE VALUE VARIABLE encoded: string = json::stringify(JsonValue::String(raw))\n"
        "\tprint(encoded)\n"
        "\tMATCH json::parse(encoded):\n"
        "\t\tCASE Success(IMMUTABLE VALUE value):\n"
        "\t\t\tprint(json::as_string(value).value_or(\"missing\") EQUAL raw)\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(\"parse failed: {message}\")\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "\"a\\u0001b\\bc\\fd\\u001Fe\\nf\\tg\\\"h\\\\i\"\n"
        "true\n",
        result.output);
}
