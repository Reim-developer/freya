#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: the build executor's json_string escaped only
   quote, backslash, and the n/r/t controls. Every other C0
   control byte (0x01, backspace, form feed, ...) passed raw
   into compile_commands.json, producing invalid JSON for
   strict parsers when a path or argument contained one.
   All C0 controls now escape, the named ones in short form
   and the rest as \u00XX, and the result round-trips
   through the std JSON parser back to the original string.
   The executor text module is internal and confined from
   user imports, so this loads the way the build host's
   executor entry does. */

void test_regression_124_json_string_control_escape(void) {
    RunResult result = run_source_internal_std(
        "import std::build_executor_text from std as text\n"
        "import std::json from std as json\n"
        "private function main() -> void:\n"
        "\tvar raw: string = "
        "\"a\\u{1}b\\u{8}c\\u{c}d\\u{1f}e\\nf\\tg\\\"h\\\\i\"\n"
        "\tvar encoded: string = text::json_string(raw)\n"
        "\tprint(encoded)\n"
        "\tmatch json::parse(encoded):\n"
        "\t\tOk(value):\n"
        "\t\t\tprint(json::as_string(value).unwrap_or(\"missing\") == raw)\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(\"parse failed: {message}\")\n"
        "\t\tend\n"
        "\tend\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "\"a\\u0001b\\u0008c\\u000cd\\u001fe\\nf\\tg\\\"h\\\\i\"\n"
        "true\n",
        result.output);
}
