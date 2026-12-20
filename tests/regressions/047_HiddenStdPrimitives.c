#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: the public surface exposed every native primitive
   as std.<name>, including a 20-argument positional HTTP request,
   beside the typed module APIs. Only the listed language
   builtins stay under std.*; a user program calling a hidden
   primitive is rejected with a diagnostic naming the module to
   import, while the module wrapper itself keeps working. The
   ffi wrappers are unsafe functions, so hiding the primitives
   does not swallow the unsafe boundary. */
void test_regression_047_hidden_std_primitives(void) {
    RunResult result = run_source(
        "function main() -> void:\n"
        "\tprint(std.json_parse(\"1\").is_ok())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "'std.json_parse' is not part of the public surface; use "
        "'json.parse' from \"std/json\""));
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "import \"std/json\" as json and call json.parse(...)"));

    result = run_source(
        "function main() -> void:\n"
        "\tprint(std.http_request(\"GET\", \"http://127.0.0.1/\", "
        "[], \"\", 0, false, \"\", \"\", \"\", \"\", false, 1, 1, 0, "
        "\"auto\", \"\", \"\", \"\", false, []).is_err())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "use 'https.request' from "
                                "\"std/https\""));

    /* The wrapper surface works, and the listed builtins stay. */
    result = run_source(
        "import \"std/json\" as json\n"
        "function main() -> void:\n"
        "\tprint(json.parse(\"[1, 2]\").is_ok())\n"
        "\tprint(len(std.args()))\n"
        "\tprint(std.env(\"FREYA_REGRESSION_UNSET\").is_none())\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\n0\ntrue\n", result.output);

    /* An unsafe function requires unsafe at the call site and
       cannot be used as a value. */
    result = run_source(
        "import \"std/ffi\" as ffi\n"
        "function main() -> void:\n"
        "\tlet p: ptr = ffi.alloc(8)\n"
        "\tprint(ffi.is_null(p))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "call to unsafe function 'ffi.alloc' is outside an "
        "unsafe expression"));

    result = run_source(
        "unsafe function twice(x: int) -> int:\n"
        "\treturn x * 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tlet f: fn(int) -> int = twice\n"
        "\tprint(f(21))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(
        result.diagnostics,
        "unsafe function 'twice' cannot be used as a value"));

    result = run_source(
        "unsafe function twice(x: int) -> int:\n"
        "\treturn x * 2\n"
        "end\n"
        "function main() -> void:\n"
        "\tprint(unsafe twice(21))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("42\n", result.output);
}
