#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

void test_regression_001_assign_to_temporary(void);
void test_regression_002_string_embedded_nul(void);
void test_regression_003_huge_int_literal(void);

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_regression_001_assign_to_temporary);
    RUN_TEST(test_regression_002_string_embedded_nul);
    RUN_TEST(test_regression_003_huge_int_literal);
    return UNITY_END();
}
