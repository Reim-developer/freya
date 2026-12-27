#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: parser error recovery in a declaration member
   loop (enum, struct, trait, implement, class) synchronized to the
   next line but stopped at else/elif, which those loops do
   not consume, so "enum Shape:else" looped forever allocating
   variants (found by libFuzzer as an out-of-memory). Member
   recovery must always make progress. */
void test_regression_046_parser_member_recovery_progress(void) {
    RunResult result = run_source("private enumeration Shape:else\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "expected a variant name"));
    result = run_source("private structure Box:else if\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "expected a field name"));
}
