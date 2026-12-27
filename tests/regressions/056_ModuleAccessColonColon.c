#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: module access was alias.name and the native
   surface was std.name, so a module function, a field access,
   and a builtin all read the same. Module access is now
   alias::name for calls, types, constants, and use bindings;
   the seven language builtins are plain names; the removed
   forms are caret diagnostics naming the new form, with no
   legacy alias. */
void test_regression_056_module_access_colon_colon(void) {
    RunResult result = run_source(
        "import std::math from std as math\n"
        "import std::collections from std as collections\n"
        "private use math::gcd as greatest\n"
        "private function main() returns void:\n"
        "\tprint(math::gcd(48, 36))\n"
        "\tprint(greatest(48, 36))\n"
        "\tmutable variable heap: collections::Heap<integer> =\n"
        "\t\tcollections::heap_new<integer>()\n"
        "\theap.push<integer>(7)\n"
        "\tprint(heap.pop<integer>().value_or(0))\n"
        "\tprint(env(\"FREYA_REGRESSION_UNSET\").is_none())\n"
        "\tprint(len(args()))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("12\n12\n7\ntrue\n0\n", result.output);

    result = run_source(
        "import std::math from std as math\n"
        "private function main() returns void:\n"
        "\tprint(math.gcd(48, 36))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module access uses '::', not '.': 'math.gcd' is not "
        "valid"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "help: write 'math::gcd'"));

    result = run_source(
        "private function main() returns void:\n"
        "\tstd.exit(3)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'std.exit' is not valid: 'exit' is a plain builtin"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "help: write 'exit(...)'"));

    result = run_source(
        "import std::math from std as math\n"
        "private function main() returns void:\n"
        "\tvariable value: math.Box<integer> = new math::Box<integer>(value: 1)\n"
        "\tprint(value.value)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "help: write 'math::Box'"));
}
