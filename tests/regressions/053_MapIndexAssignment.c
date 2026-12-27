#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: assignment through a map index, as in m["a"] = 2,
   passed the checker and reached the VM store path, which read
   the string key as an array index and reported a garbage index
   bound. Map entries are written with insert(key, value); the
   checker now rejects index assignment into a map, including
   through a nested path, with a diagnostic naming insert. */
void test_regression_053_map_index_assignment(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable m: Map<string, integer> = Map<string, integer> { \"a\": 1 }\n"
        "\tm[\"a\"] = 2\n"
        "\tprint(m[\"a\"])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "cannot assign to a map entry"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "insert"));

    result = run_source(
        "private structure Point:\n"
        "\tpublic field x: integer\n"
        "end\n"
        "private function main() returns void:\n"
        "\tmutable variable m: Map<string, Point> = "
        "Map<string, Point> { \"a\": new Point(x: 1) }\n"
        "\tm[\"a\"].x = 2\n"
        "\tprint(m[\"a\"].x)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "cannot assign to a map entry"));

    /* The documented write path still works. */
    result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable m: Map<string, integer> = Map<string, integer> { \"a\": 1 }\n"
        "\tvariable previous: Option<integer> = m.insert(\"a\", 2)\n"
        "\tprint(m[\"a\"])\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n", result.output);
}
