#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: the public surface exposed every native primitive
   beside the typed module APIs, including a 20-argument
   positional HTTP request. Only the listed plain language
   builtins are callable unqualified; a user program calling a
   hidden primitive, through the removed std. form or through
   builtin::, is rejected with a diagnostic naming the module
   to import, while the module wrapper itself keeps working.
   The ffi wrappers are unsafe functions, so hiding the
   primitives does not swallow the unsafe boundary. */
void test_regression_047_hidden_std_primitives(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(std.json_parse(\"1\").is_success())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'std.json_parse' is not valid: module access uses '::'"));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "FROM std IMPORT json and call json::parse(...)"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(builtin::json_parse(\"1\").is_success())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'builtin::json_parse' is not part of the public "
        "surface; use 'json::parse' from 'std::json'"));

    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(std.http_request(\"GET\", \"http://127.0.0.1/\", ARRAY END, EMPTY STRING, 0, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 1, 1, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).is_failure())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "FROM std IMPORT https and call https::request(...)"));

    /* The wrapper surface works, and the listed builtins stay. */
    result = run_source(
        "FROM std IMPORT json\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(json::parse(\"[1, 2]\").is_success())\n"
        "\tprint(len(args()))\n"
        "\tprint(env(\"FREYA_REGRESSION_UNSET\").is_none())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n0\ntrue\n", result.output);

    /* An unsafe function requires unsafe at the call site and
       cannot be used as a value. */
    result = run_source(
        "FROM std IMPORT ffi\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE p: pointer = ffi::alloc(8)\n"
        "\tprint(ffi::is_null(p))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "call to unsafe function 'ffi::alloc' is outside an "
        "unsafe expression"));

    result = run_source(
        "PRIVATE UNSAFE FUNCTION twice(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x * 2\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE f: Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE integer = twice\n"
        "\tprint(f(21))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "unsafe function 'twice' cannot be used as a value"));

    result = run_source(
        "PRIVATE UNSAFE FUNCTION twice(IMMUTABLE VALUE x: integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN x * 2\n"
        "END FUNCTION twice\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(UNSAFE twice(21))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
