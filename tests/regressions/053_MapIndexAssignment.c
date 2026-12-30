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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tBIND 2 TO m AT \"a\"\n"
        "\tprint(m AT \"a\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "cannot assign to a map entry"));
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics, "insert"));

    result = run_source(
        "PRIVATE STRUCTURE Point:\n"
        "\tPUBLIC MUTABLE VALUE FIELD x: integer\n"
        "END STRUCTURE Point\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO Point = Map OF string TO Point { \"a\": NEW Point(x: 1) }\n"
        "\tBIND 2 TO m AT \"a\".x\n"
        "\tprint(m AT \"a\".x)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "cannot assign to a map entry"));

    /* The documented write path still works. */
    result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer { \"a\": 1 }\n"
        "\tIMMUTABLE VALUE VARIABLE previous: Maybe OF integer = m.insert(\"a\", 2)\n"
        "\tprint(m AT \"a\")\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("2\n", result.output);
}
