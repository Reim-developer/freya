#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

void test_regression_001_assign_to_temporary(void);
void test_regression_002_string_embedded_nul(void);
void test_regression_003_huge_int_literal(void);
void test_regression_004_two_node_cycle_collect(void);
void test_regression_005_recursive_generic_expansion(void);
void test_regression_006_diamond_import_rename_order(void);

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_regression_001_assign_to_temporary);
    RUN_TEST(test_regression_002_string_embedded_nul);
    RUN_TEST(test_regression_003_huge_int_literal);
    RUN_TEST(test_regression_004_two_node_cycle_collect);
    RUN_TEST(test_regression_005_recursive_generic_expansion);
    RUN_TEST(test_regression_006_diamond_import_rename_order);
    return UNITY_END();
}
