#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: map buckets cache the low hash bits beside the
   entry position so rehashing never rehashes keys. A remove
   shifts entries, so the rebuild must renumber slots past the
   removed index, and clear must drop every slot; getting either
   wrong loses or resurrects keys after growth. */
void test_regression_048_map_remove_rehash(void) {
    RunResult result = run_source(
        "private function main() returns void:\n"
        "\tmutable variable scores: Map<string, integer> = Map<string, integer> {}\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 500:\n"
        "\t\tscores.insert(\"key{i}\", i)\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\ti = 0\n"
        "\twhile i < 500:\n"
        "\t\tif i % 2 == 0:\n"
        "\t\t\tscores.remove(\"key{i}\")\n"
        "\t\tend\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tmutable variable total: integer = 0\n"
        "\ti = 0\n"
        "\twhile i < 500:\n"
        "\t\ttotal = total + scores.get(\"key{i}\").value_or(-1)\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(total)\n"
        "\tprint(len(scores))\n"
        "\tscores.clear()\n"
        "\tprint(len(scores))\n"
        "\tprint(scores.get(\"key1\").is_none())\n"
        "\tscores.insert(\"key1\", 7)\n"
        "\tprint(scores.get(\"key1\").value_or(0))\n"
        "end\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    /* Odd keys sum to 62500; the 250 removed even keys each
       contribute the -1 default. */
    TEST_ASSERT_EQUAL_STRING("62250\n250\n0\ntrue\n7\n",
                             result.output);
}
