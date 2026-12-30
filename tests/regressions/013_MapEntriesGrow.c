#include "../test_util.h"
#include "unity.h"

/* Regression: growing a map's entries array copied key/value
   ownership into the new array, then released the old array, which
   recursively released the transferred string keys. Inserting
   enough distinct string keys to grow the table (past 8 entries)
   corrupted the heap and crashed. Found by a map benchmark. */
void test_regression_013_map_entries_grow(void) {
    RunResult result = run_source(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE m: Map OF string TO integer = Map OF string TO integer {}\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
        "\t\tm.insert(\"key{i}\", i)\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tFOR IMMUTABLE VALUE i: integer IN 0..1000:\n"
        "\t\tBIND total + (m.get(\"key{i}\").value_or(-1)) TO total\n"
        "\tEND\n"
        "\tprint(len(m))\n"
        "\tprint(total)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1000\n499500\n", result.output);
}
