#include "../test_util.h"
#include "unity.h"

/* Regression: growing a map's entries array copied key/value
   ownership into the new array, then released the old array, which
   recursively released the transferred string keys. Inserting
   enough distinct string keys to grow the table (past 8 entries)
   corrupted the heap and crashed. Found by a map benchmark. */
void test_regression_013_map_entries_grow(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable m: Map<string, integer> = Map<string, integer> {}\n"
        "\tfor i: integer in 0..1000:\n"
        "\t\tm.insert(\"key{i}\", i)\n"
        "\tend\n"
        "\tmutable variable total: integer = 0\n"
        "\tfor i: integer in 0..1000:\n"
        "\t\ttotal += m.get(\"key{i}\").value_or(-1)\n"
        "\tend\n"
        "\tprint(len(m))\n"
        "\tprint(total)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1000\n499500\n", result.output);
}
