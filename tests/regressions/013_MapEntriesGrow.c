#include "../test_util.h"
#include "unity.h"

/* Regression: growing a map's entries array copied key/value
   ownership into the new array, then released the old array, which
   recursively released the transferred string keys. Inserting
   enough distinct string keys to grow the table (past 8 entries)
   corrupted the heap and crashed. Found by a map benchmark. */
void test_regression_013_map_entries_grow(void) {
    RunResult result = run_source(
        "private function main() -> void:\n"
        "\tmutable var m: Map<string, int> = Map<string, int> {}\n"
        "\tfor i: int in 0..1000:\n"
        "\t\tm.insert(\"key{i}\", i)\n"
        "\tend\n"
        "\tmutable var total: int = 0\n"
        "\tfor i: int in 0..1000:\n"
        "\t\ttotal += m.get(\"key{i}\").unwrap_or(-1)\n"
        "\tend\n"
        "\tprint(len(m))\n"
        "\tprint(total)\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("1000\n499500\n", result.output);
}
