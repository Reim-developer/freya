#include "unity.h"
#include "../test_util.h"

/* Regression: a huge interpolation format width or precision
   overflowed atoi (undefined behavior) or truncated through an
   integer cast, slipping past the checker's at-most-1000 limit
   instead of producing its diagnostic. */
void test_regression_014_huge_format_spec(void) {
    static const char *const specs[] = {
        "{x:99999999999999999999.2}",
        "{x:8.99999999999999999999}",
        "{x:4294967296}",
        "{x:8.4294967296}",
        "{x:2147483648.2}",
    };
    size_t i;
    for (i = 0; i < sizeof specs / sizeof specs[0]; i++) {
        char source[256];
        RunResult result;
        snprintf(source, sizeof source,
                 "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                 "\tIMMUTABLE VALUE VARIABLE x: float = 1.5\n"
                 "\tprint(\"%s\")\n"
                 "END FUNCTION main\n",
                 specs[i]);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, result.status, specs[i]);
        TEST_ASSERT_EQUAL_STRING("", result.output);
        TEST_ASSERT_NOT_NULL_MESSAGE(
            strstr(result.diagnostics, "at most 1000"), specs[i]);
    }
    {
        RunResult result = run_source(
            "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
            "\tIMMUTABLE VALUE VARIABLE x: float = 1.5\n"
            "\tprint(\"{x:8.2}\")\n"
            "END FUNCTION main\n");
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("    1.50\n", result.output);
    }
}
