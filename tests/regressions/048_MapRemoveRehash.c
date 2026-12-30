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
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMUTABLE VALUE VARIABLE scores: Map OF string TO integer = Map OF string TO integer {}\n"
        "\tMUTABLE VALUE VARIABLE i: integer = 0\n"
        "\tWHILE i LESS THAN 500:\n"
        "\t\tscores.insert(\"key{i}\", i)\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 500:\n"
        "\t\tIF i % 2 EQUAL 0:\n"
        "\t\t\tscores.remove(\"key{i}\")\n"
        "\t\tEND\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tMUTABLE VALUE VARIABLE total: integer = 0\n"
        "\tBIND 0 TO i\n"
        "\tWHILE i LESS THAN 500:\n"
        "\t\tBIND total + scores.get(\"key{i}\").value_or(-1) TO total\n"
        "\t\tBIND i + 1 TO i\n"
        "\tEND\n"
        "\tprint(total)\n"
        "\tprint(len(scores))\n"
        "\tscores.clear()\n"
        "\tprint(len(scores))\n"
        "\tprint(scores.get(\"key1\").is_none())\n"
        "\tscores.insert(\"key1\", 7)\n"
        "\tprint(scores.get(\"key1\").value_or(0))\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    /* Odd keys sum to 62500; the 250 removed even keys each
       contribute the -1 default. */
    TEST_ASSERT_EQUAL_STRING("62250\n250\n0\ntrue\n7\n",
                             result.output);
}
