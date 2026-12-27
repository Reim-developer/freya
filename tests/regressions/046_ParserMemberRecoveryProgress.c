#include "unity.h"
#include "../test_util.h"

#include <string.h>

/* Regression: parser error recovery in a declaration member
   loop (enumeration, structure, trait, implement, class)
   synchronized to the next line but stopped at else, which
   those loops do not consume, so "enumeration Shape:else"
   looped forever allocating
   variants (found by libFuzzer as an out-of-memory). Member
   recovery must always make progress. */
void test_regression_046_parser_member_recovery_progress(void) {
    RunResult result = run_source("PRIVATE ENUMERATION Shape:ELSE\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "expected a variant name"));
    result = run_source("PRIVATE STRUCTURE Box:ELSE IF\n");
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_NOT_NULL(
        strstr(result.diagnostics, "expected 'FIELD'"));
}
