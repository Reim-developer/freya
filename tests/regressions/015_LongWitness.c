#include "unity.h"
#include "../test_util.h"

/* Regression: the exhaustiveness witness for a struct with many
   long field names overflowed a fixed 1024-byte buffer, because
   snprintf would-be lengths were added to the used count
   unchecked and the next append wrote out of bounds (segfault
   on a non-exhaustive match). The witness now truncates. */
void test_regression_015_long_witness(void) {
    static char source[16384];
    size_t used = 0;
    int i;
    RunResult result;
    used += (size_t)snprintf(source + used, sizeof source - used,
                             "PRIVATE STRUCTURE Big:\n");
    for (i = 0; i < 80; i++) {
        used += (size_t)snprintf(
            source + used, sizeof source - used,
            "\tPUBLIC MUTABLE VALUE FIELD field_number_%03d_with_a_long_name: integer\n", i);
    }
    used += (size_t)snprintf(source + used, sizeof source - used,
                             "END STRUCTURE Big\n"
                             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
                             "\tIMMUTABLE VALUE VARIABLE b: Big = NEW Big(");
    for (i = 0; i < 80; i++) {
        used += (size_t)snprintf(
            source + used, sizeof source - used,
            "%sfield_number_%03d_with_a_long_name: 0",
            i == 0 ? "" : ", ", i);
    }
    snprintf(source + used, sizeof source - used,
             ")\n"
             "\tprint(MATCH b { CASE Big { field_number_000_with_a_long_name: 0, .. } THEN 1 })\n"
             "END FUNCTION main\n");
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "not exhaustive"),
        result.diagnostics);
}
