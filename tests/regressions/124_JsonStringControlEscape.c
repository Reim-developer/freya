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
        "import std::json from std as json\n"
        "private function main() returns void:\n"
        "\tvariable raw: string = "
        "\"a\\u{1}b\\u{8}c\\u{c}d\\u{1f}e\\nf\\tg\\\"h\\\\i\"\n"
        "\tvariable encoded: string = "
        "json::stringify(JsonValue::String(raw))\n"
        "\tprint(encoded)\n"
        "\tmatch json::parse(encoded):\n"
        "\t\tcase Success(value):\n"
        "\t\t\tprint(json::as_string(value).value_or(\"missing\") == raw)\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\tprint(\"parse failed: {message}\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "\"a\\u0001b\\bc\\fd\\u001Fe\\nf\\tg\\\"h\\\\i\"\n"
        "true\n",
        result.output);
}
