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
        "IMPORT std::math FROM std AS math\n"
        "IMPORT std::collections FROM std AS collections\n"
        "PRIVATE USE math::gcd AS greatest\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(math::gcd(48, 36))\n"
        "\tprint(greatest(48, 36))\n"
        "\tMUTABLE VARIABLE heap: collections::Heap OF integer =\n"
        "\t\tcollections::heap_new OF integer()\n"
        "\theap.push OF integer(7)\n"
        "\tprint(heap.pop OF integer().value_or(0))\n"
        "\tprint(env(\"FREYA_REGRESSION_UNSET\").is_none())\n"
        "\tprint(len(args()))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("12\n12\n7\ntrue\n0\n", result.output);

    result = run_source(
        "IMPORT std::math FROM std AS math\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(math.gcd(48, 36))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "module access uses '::', not '.': 'math.gcd' is not "
        "valid"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "help: write 'math::gcd'"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tstd.exit(3)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'std.exit' is not valid: 'exit' is a plain builtin"));
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "help: write 'exit(...)'"));

    result = run_source(
        "IMPORT std::math FROM std AS math\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tVARIABLE value: math.Box OF integer = NEW math::Box OF integer(value: 1)\n"
        "\tprint(value.value)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics, "help: write 'math::Box'"));
}
