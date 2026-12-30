#include <stdlib.h>
#include <string.h>

#include "../test_util.h"
#include "unity.h"

/* Regression: a long left-associative chain (1 + 1 + ...,
   5000 terms) parsed iteratively but built a left-deep AST,
   and the checker recursed down the spine until the process
   segfaulted; deeply nested blocks (20000 if statements)
   overflowed the parser the same way, and a long postfix
   chain (xs[0][0]...) built the same spine. Expression
   chains and block nesting are bounded at 512 now, far
   beyond hand-written code: past the bound the program is
   refused with a diagnostic, inside it runs normally. */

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

void test_regression_099_deep_chain_stack_overflow(void) {
    RunResult result;
    char *source;

    /* Inside the bound a long chain still evaluates. */
    source = repeat_join("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1",
                         " + 1", 400, ")\n"
                         	"END FUNCTION main\n");
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT(0, result.status);
    TEST_ASSERT_EQUAL_STRING("401\n", result.output);
    free(source);

    /* Past the bound it is a refusal, not a segfault. */
    source = repeat_join("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
    	"\tprint(1",
                         " + 1", 5000, ")\n"
                         	"END FUNCTION main\n");
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    free(source);

    /* Postfix chains build the same left spine. */
    source = repeat_join(
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tIMMUTABLE VALUE VARIABLE xs: ARRAY OF (ARRAY OF integer) = ARRAY ARRAY 1 END END\n"
        "\tprint(xs",
        "[0]", 5000, ")\n"
        	"END FUNCTION main\n");
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    free(source);

    /* Nested blocks inside the bound run; past it they are
       refused instead of overflowing the parser stack. */
    {
        char *open = repeat_join("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n",
                                 "\tIF TRUE:\n", 100,
                                 "\tprint(7)\n");
        char *close = repeat_join("", "\tEND\n", 100, "END FUNCTION main\n");
        source = (char *)malloc(strlen(open) + strlen(close) + 1);
        TEST_ASSERT_NOT_NULL(source);
        strcpy(source, open);
        strcat(source, close);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT(0, result.status);
        TEST_ASSERT_EQUAL_STRING("7\n", result.output);
        free(open);
        free(close);
        free(source);
    }
    {
        char *open = repeat_join("PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n",
                                 "\tIF TRUE:\n", 5000,
                                 "\tprint(7)\n");
        char *close = repeat_join("", "\tEND\n", 5000, "END FUNCTION main\n");
        source = (char *)malloc(strlen(open) + strlen(close) + 1);
        TEST_ASSERT_NOT_NULL(source);
        strcpy(source, open);
        strcat(source, close);
        result = run_source(source);
        TEST_ASSERT_EQUAL_INT(1, result.status);
        free(open);
        free(close);
        free(source);
    }
}
