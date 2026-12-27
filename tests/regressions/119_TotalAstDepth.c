#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: the parser bounds each nesting dimension
   alone (64 nesting, 512 chain, 512 blocks), but combined
   maxima and macro amplification build trees far deeper
   than either bound. Five hundred nested blocks around a
   400-term chain is legal in each dimension and segfaulted
   the checker on a 1 MiB stack; a macro template nesting
   60 deep that invokes itself expands 64 levels into a
   tree thousands of levels deep and segfaulted macro
   expansion the same way, in expression and in type
   position. Total tree depth is now bounded at 512 levels
   in macro expansion, the first recursive walk, and the
   checker enforces the same total for trees that reach it
   without expansion. A tree at the bound in one dimension
   still compiles. */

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

static char *nested_blocks(int blocks, int chain) {
    char *open = repeat_join("PRIVATE FUNCTION main() RETURNS void:\n",
                             "\tIF TRUE:\n", blocks, "\tprint(1");
    char *middle = repeat_join("", " + 1", chain, ")\n");
    char *close = repeat_join("", "\tEND\n", blocks, "END FUNCTION main\n");
    char *source = (char *)malloc(strlen(open) + strlen(middle) +
                                  strlen(close) + 1);
    TEST_ASSERT_NOT_NULL(source);
    strcpy(source, open);
    strcat(source, middle);
    strcat(source, close);
    free(open);
    free(middle);
    free(close);
    return source;
}

static void expect_too_deep(char *source) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "nested too deeply"),
        result.diagnostics);
    free(source);
}

static void expect_runs(char *source, const char *output) {
    RunResult result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(output, result.output);
    free(source);
}

void test_regression_119_total_ast_depth(void) {
    /* Macro amplification in expression position: each
       expansion wraps the next in 60 negations. */
    expect_too_deep(repeat_join(
        "PRIVATE MACRO_RULES! deep:\n"
        "\t() THEN { ", "NOT ", 60,
        "deep!() }\n"
        "END MACRO_RULES deep\n"
        "PRIVATE FUNCTION main() RETURNS void:\n"
        "\tprint(deep!())\n"
        "END FUNCTION main\n"));

    /* Macro amplification in type position. */
    {
        char *open = repeat_join(
            "PRIVATE MACRO_RULES! deep:\n"
            "\t() THEN { ", "Maybe OF (",
            60, "deep!()");
        char *close = repeat_join(
            "", ")", 60,
            " }\n"
            "END MACRO_RULES deep\n"
            "PRIVATE FUNCTION f(x: deep!()) RETURNS integer:\n"
            "\tRETURN 1\n"
            "END FUNCTION f\n"
            "PRIVATE FUNCTION main() RETURNS void:\n"
            "\tprint(1)\n"
            "END FUNCTION main\n");
        char *source =
            (char *)malloc(strlen(open) + strlen(close) + 1);
        TEST_ASSERT_NOT_NULL(source);
        strcpy(source, open);
        strcat(source, close);
        free(open);
        free(close);
        expect_too_deep(source);
    }

    /* Combined maxima: each dimension inside its parser
       bound, the total far past the walk budget. */
    expect_too_deep(nested_blocks(500, 400));
    expect_too_deep(nested_blocks(500, 100));

    /* At the total bound in one dimension, and combined
       nesting inside it, programs still compile and run. */
    expect_runs(nested_blocks(0, 511), "512\n");
    expect_runs(nested_blocks(400, 100), "101\n");
    expect_runs(nested_blocks(500, 11), "12\n");
    expect_runs(repeat_join(
                    "PRIVATE MACRO_RULES! deep:\n"
                    "\t() THEN { ",
                    "NOT ", 10,
                    "TRUE }\n"
                    "END MACRO_RULES deep\n"
                    "PRIVATE FUNCTION main() RETURNS void:\n"
                    "\tprint(deep!())\n"
                    "END FUNCTION main\n"),
                "true\n");
}
