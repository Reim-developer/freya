#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: qualified names were built by joining the
   accumulated qualifier with each new segment, copying the
   whole prefix per segment and retaining every intermediate
   string in the arena. A 20000-segment type qualifier
   (a::a::...::T, 60 KB of source) took seconds and hundreds
   of megabytes; the cost was quadratic in the segment count
   at every chain site (type, expression, pattern, trait
   bound, import path, annotation). Segments now collect and
   join once, so construction is linear and no segment cap
   changes the language: a long qualifier is still refused
   for naming an unknown module, just promptly. The cases
   below are sized so the quadratic build needs gigabytes of
   copying and arena retention, while the linear build is
   instant; the elapsed bound is loose enough for slow CI
   and far below the old cost. */

static char *repeat_join(const char *prefix, const char *piece,
                         int count, const char *suffix) {
    size_t size = strlen(prefix) + strlen(piece) * (size_t)count +
                  strlen(suffix) + 1;
    char *buffer = (char *)malloc(size);
    size_t used = 0;
    int i;
    TEST_ASSERT_NOT_NULL(buffer);
    used += (size_t)snprintf(buffer + used, size - used, "%s",
                             prefix);
    for (i = 0; i < count; i++) {
        used += (size_t)snprintf(buffer + used, size - used, "%s",
                                 piece);
    }
    snprintf(buffer + used, size - used, "%s", suffix);
    return buffer;
}

static double elapsed_since(clock_t start) {
    return (double)(clock() - start) / (double)CLOCKS_PER_SEC;
}

void test_regression_117_qualified_name_linear(void) {
    RunResult result;
    char *source;
    clock_t start;

    /* A short qualified name still resolves exactly as
       before: the qualifier is every segment before the
       type name. */
    result = run_source(
        "FROM std IMPORT build\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);

    /* Type qualifier: the audited form. */
    source = repeat_join("PUBLIC FUNCTION f(IMMUTABLE VALUE x: ", "a::", 60000,
                         "T) RETURNS IMMUTABLE VALUE integer:\n"
                         "\tRETURN 1\n"
                         "END FUNCTION f\n"
                         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                         "\tprint(1)\n"
                         "END FUNCTION main\n");
    start = clock();
    result = run_source(source);
    TEST_ASSERT_TRUE(elapsed_since(start) < 5.0);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(strstr(result.diagnostics,
                                "unknown module"));
    free(source);

    /* Expression qualifier chain. */
    source = repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(", "a::", 60000,
        "f())\n"
        "END FUNCTION main\n");
    start = clock();
    result = run_source(source);
    free(source);
    TEST_ASSERT_TRUE(elapsed_since(start) < 5.0);
    TEST_ASSERT_EQUAL_INT(1, result.status);

    /* Pattern qualifier chain. */
    source = repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE x: integer = 1\n"
        "\tMATCH x:\n"
        "\t\t",
        "a::", 60000,
        "V:\n"
        "\t\t\tprint(1)\n"
        "\t\t_:\n"
        "\t\t\tprint(0)\n"
        "\tEND\n"
        "END FUNCTION main\n");
    start = clock();
    result = run_source(source);
    free(source);
    TEST_ASSERT_TRUE(elapsed_since(start) < 5.0);
    TEST_ASSERT_EQUAL_INT(1, result.status);

    /* Trait bound qualifier chain. */
    source = repeat_join("PRIVATE GENERIC FUNCTION f(IMMUTABLE VALUE x: T) WHERE T: ",
                         "a::", 60000,
                         "Trait RETURNS IMMUTABLE VALUE integer:\n"
                         "\tRETURN 1\n"
                         "END FUNCTION f\n"
                         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                         "\tprint(1)\n"
                         "END FUNCTION main\n");
    start = clock();
    result = run_source(source);
    free(source);
    TEST_ASSERT_TRUE(elapsed_since(start) < 5.0);
    TEST_ASSERT_EQUAL_INT(1, result.status);

    /* Import path chain. */
    source = repeat_join("IMPORT ", "a::", 60000,
                         "b FROM a\n"
                         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                         "\tprint(1)\n"
                         "END FUNCTION main\n");
    start = clock();
    result = run_source(source);
    free(source);
    TEST_ASSERT_TRUE(elapsed_since(start) < 5.0);
    TEST_ASSERT_EQUAL_INT(1, result.status);

    /* Annotation name chain. */
    source = repeat_join("ANNOTATIONS\n\t", "a::", 60000,
                         "note()\n"
                         "END\n"
                         "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                         "\tprint(1)\n"
                         "END FUNCTION main\n");
    start = clock();
    result = run_source(source);
    free(source);
    TEST_ASSERT_TRUE(elapsed_since(start) < 5.0);
    TEST_ASSERT_EQUAL_INT(1, result.status);
}
