#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: the expression depth limit was checked only
   at the leaf (primary expression, named type), but prefix
   chains (not, -, ~, await, unsafe), right-associative
   power chains, and parenthesized and function types all
   recurse once per operator before any leaf is reached, so
   tens of thousands of frames accumulated and the process
   segfaulted on a 1 MiB stack instead of diagnosing. Array
   suffixes built the same spine iteratively (integer followed
   by 20000 []) and the recursive checker type walks
   overflowed on the result. Every form
   now checks the existing depth limit at entry, or counts
   its iterative spine against the same total, and refuses
   with the nested-too-deeply diagnostic. Nesting at the
   limit still compiles, with the same boundary the leaf
   check always enforced. */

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

void test_regression_118_parser_nesting_depth(void) {
    /* Prefix operator chains. */
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(", "NOT ", 20000,
        "TRUE)\n"
        "END FUNCTION main\n"));
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(", "- ", 20000,
        "1)\n"
        "END FUNCTION main\n"));
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(", "~", 20000,
        "1)\n"
        "END FUNCTION main\n"));
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(", "AWAIT ",
        20000, "1)\n"
        	"END FUNCTION main\n"));
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(", "UNSAFE ",
        20000, "1)\n"
        	"END FUNCTION main\n"));

    /* Right-associative power chain. */
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1", " ** 1",
        20000, ")\n"
        	"END FUNCTION main\n"));

    /* Type nesting: parentheses, function return types,
       generic arguments, and array suffixes. */
    {
        char *open = repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: ", "(",
                                 20000, "integer");
        char *close = repeat_join("", ")", 20000,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN 1\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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
    expect_too_deep(repeat_join(
        "PRIVATE FUNCTION f(IMMUTABLE VALUE x: ", "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE ", 20000,
        "integer) RETURNS IMMUTABLE VALUE integer:\n"
        "\tRETURN 1\n"
        "END FUNCTION f\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(1)\n"
        "END FUNCTION main\n"));
    {
        char *open = repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: ",
                                 "Maybe OF (", 19999, "Maybe OF integer");
        char *close = repeat_join("", ")", 19999,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN 1\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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
    {
        char *open = repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: ",
                                 "ARRAY OF (", 19999,
                                 "ARRAY OF integer");
        char *close = repeat_join("", ")", 19999,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN 1\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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
    /* Suffixes count toward total type depth, including
       suffixes stacked between generic levels. */
    {
        char *open = repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: Maybe OF (",
                                 "ARRAY OF (", 63,
                                 "ARRAY OF integer");
        char *close = repeat_join("", ")", 64,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN 1\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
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

    /* Nesting at the limit still compiles, at the same
       boundary the leaf check always enforced: 64 prefix
       operators in return position, 65 power terms, 64
       parenthesized, function, or array type levels. */
    expect_runs(repeat_join(
                    "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE boolean:\n"
                    "\tRETURN ",
                    "NOT ", 64,
                    "TRUE\n"
                    "END FUNCTION f\n"
                    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                    "\tprint(f())\n"
                    "END FUNCTION main\n"),
                "true\n");
    expect_runs(repeat_join(
                    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                    "\tprint(",
                    "- ", 64, "1)\n"
                    	"END FUNCTION main\n"),
                "1\n");
    expect_runs(repeat_join(
                    "PRIVATE FUNCTION f() RETURNS IMMUTABLE VALUE integer:\n"
                    "\tRETURN 1",
                    " ** 1", 64,
                    "\n"
                    "END FUNCTION f\n"
                    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                    "\tprint(f())\n"
                    "END FUNCTION main\n"),
                "1\n");
    {
        char *open =
            repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: ", "(", 64, "integer");
        char *close = repeat_join("", ")", 64,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN x\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                                  "\tprint(f(7))\n"
                                  "END FUNCTION main\n");
        char *source =
            (char *)malloc(strlen(open) + strlen(close) + 1);
        TEST_ASSERT_NOT_NULL(source);
        strcpy(source, open);
        strcat(source, close);
        free(open);
        free(close);
        expect_runs(source, "7\n");
    }
    expect_runs(repeat_join(
                    "PRIVATE FUNCTION f(IMMUTABLE VALUE x: ", "Function(IMMUTABLE VALUE integer) RETURNS IMMUTABLE VALUE ",
                    64,
                    "integer) RETURNS IMMUTABLE VALUE integer:\n"
                    "\tRETURN 1\n"
                    "END FUNCTION f\n"
                    "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                    "\tprint(1)\n"
                    "END FUNCTION main\n"),
                "1\n");
    {
        char *open = repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: ",
                                 "ARRAY OF (", 31,
                                 "ARRAY OF integer");
        char *close = repeat_join("", ")", 31,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN 1\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                                  "\tprint(1)\n"
                                  "END FUNCTION main\n");
        char *source =
            (char *)malloc(strlen(open) + strlen(close) + 1);
        TEST_ASSERT_NOT_NULL(source);
        strcpy(source, open);
        strcat(source, close);
        free(open);
        free(close);
        expect_runs(source, "1\n");
    }
    {
        char *open = repeat_join("PRIVATE FUNCTION f(IMMUTABLE VALUE x: ",
                                 "Maybe OF (", 31, "Maybe OF integer");
        char *close = repeat_join("", ")", 31,
                                  ") RETURNS IMMUTABLE VALUE integer:\n"
                                  "\tRETURN 1\n"
                                  "END FUNCTION f\n"
                                  "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                                  "\tprint(1)\n"
                                  "END FUNCTION main\n");
        char *source =
            (char *)malloc(strlen(open) + strlen(close) + 1);
        TEST_ASSERT_NOT_NULL(source);
        strcpy(source, open);
        strcat(source, close);
        free(open);
        free(close);
        expect_runs(source, "1\n");
    }
}
