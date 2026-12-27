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
   by 20000 []) and the recursive macro-expansion and
   checker type walks overflowed on the result. Every form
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
        "private function main() returns void:\n\tprint(", "not ", 20000,
        "true)\nend\n"));
    expect_too_deep(repeat_join(
        "private function main() returns void:\n\tprint(", "- ", 20000,
        "1)\nend\n"));
    expect_too_deep(repeat_join(
        "private function main() returns void:\n\tprint(", "~", 20000,
        "1)\nend\n"));
    expect_too_deep(repeat_join(
        "private function main() returns void:\n\tprint(", "await ",
        20000, "1)\nend\n"));
    expect_too_deep(repeat_join(
        "private function main() returns void:\n\tprint(", "unsafe ",
        20000, "1)\nend\n"));

    /* Right-associative power chain. */
    expect_too_deep(repeat_join(
        "private function main() returns void:\n\tprint(1", " ** 1",
        20000, ")\nend\n"));

    /* Type nesting: parentheses, function return types,
       generic arguments, and array suffixes. */
    {
        char *open = repeat_join("private function f(x: ", "(",
                                 20000, "integer");
        char *close = repeat_join("", ")", 20000,
                                  ") returns integer:\n\treturn 1\nend\n"
                                  "private function main() returns "
                                  "void:\n\tprint(1)\nend\n");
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
        "private function f(x: ", "Function(integer) returns ", 20000,
        "integer) returns integer:\n\treturn 1\nend\n"
        "private function main() returns void:\n\tprint(1)\nend\n"));
    {
        char *open = repeat_join("private function f(x: ",
                                 "Option<", 20000, "integer");
        char *close = repeat_join("", ">", 20000,
                                  ") returns integer:\n\treturn 1\nend\n"
                                  "private function main() returns "
                                  "void:\n\tprint(1)\nend\n");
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
        "private function f(x: integer", "[]", 20000,
        ") returns integer:\n\treturn 1\nend\n"
        "private function main() returns void:\n\tprint(1)\nend\n"));
    /* Suffixes count toward total type depth, including
       suffixes stacked between generic levels. */
    expect_too_deep(repeat_join(
        "private function f(x: Option<integer", "[]", 64,
        ">) returns integer:\n\treturn 1\nend\n"
        "private function main() returns void:\n\tprint(1)\nend\n"));

    /* Nesting at the limit still compiles, at the same
       boundary the leaf check always enforced: 64 prefix
       operators in return position, 65 power terms, 64
       parenthesized, function, or array type levels. */
    expect_runs(repeat_join(
                    "private function f() returns boolean:\n\treturn ",
                    "not ", 64,
                    "true\nend\n"
                    "private function main() returns void:\n"
                    "\tprint(f())\nend\n"),
                "true\n");
    expect_runs(repeat_join(
                    "private function main() returns void:\n\tprint(",
                    "- ", 64, "1)\nend\n"),
                "1\n");
    expect_runs(repeat_join(
                    "private function f() returns integer:\n\treturn 1",
                    " ** 1", 64,
                    "\nend\n"
                    "private function main() returns void:\n"
                    "\tprint(f())\nend\n"),
                "1\n");
    {
        char *open =
            repeat_join("private function f(x: ", "(", 64, "integer");
        char *close = repeat_join("", ")", 64,
                                  ") returns integer:\n\treturn x\nend\n"
                                  "private function main() returns "
                                  "void:\n\tprint(f(7))\nend\n");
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
                    "private function f(x: ", "Function(integer) returns ",
                    64,
                    "integer) returns integer:\n\treturn 1\nend\n"
                    "private function main() returns void:\n"
                    "\tprint(1)\nend\n"),
                "1\n");
    expect_runs(repeat_join(
                    "private function f(x: integer", "[]", 64,
                    ") returns integer:\n\treturn 1\nend\n"
                    "private function main() returns void:\n"
                    "\tprint(1)\nend\n"),
                "1\n");
    {
        char *open = repeat_join("private function f(x: ",
                                 "Option<", 32, "integer");
        char *close = repeat_join("", ">", 32,
                                  ") returns integer:\n\treturn 1\nend\n"
                                  "private function main() returns "
                                  "void:\n\tprint(1)\nend\n");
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
