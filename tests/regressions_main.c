#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

void test_regression_001_assign_to_temporary(void);
void test_regression_002_string_embedded_nul(void);
void test_regression_003_huge_int_literal(void);
void test_regression_004_two_node_cycle_collect(void);
void test_regression_005_recursive_generic_expansion(void);
void test_regression_006_diamond_import_rename_order(void);
void test_regression_007_nested_generic_shift_token(void);
void test_regression_008_generic_iterator_writeback(void);
void test_regression_009_range_membership_grouping(void);
void test_regression_010_user_iterator_adapter(void);
void test_regression_011_function_field_call(void);
void test_regression_012_core_method_arity(void);
void test_regression_013_map_entries_grow(void);
void test_regression_014_huge_format_spec(void);
void test_regression_015_long_witness(void);
void test_regression_016_jit_entry_under_ubsan(void);
void test_regression_017_class_init_unnamed_param(void);
void test_regression_018_generator_cycle_threshold(void);
void test_regression_019_overwrite_cycle_edge(void);
void test_regression_020_copy_on_write_growth(void);
void test_regression_021_jit_loop_in_main(void);
void test_regression_022_osr_loop_in_helper(void);
void test_regression_023_allocation_pooling(void);
void test_regression_024_core_method_routing(void);
void test_regression_025_macro_nested_repetition(void);
void test_regression_026_jit_ptr_retain(void);
void test_regression_027_async_recv_enum_index(void);
void test_regression_028_async_jit_sanitizer_entry(void);
void test_regression_029_nested_block_comment(void);
void test_regression_030_quote_literal_text(void);
void test_regression_031_random_bytes_hex(void);
void test_regression_032_http_url_validation(void);
void test_regression_033_bounded_channel_scheduler(void);
void test_regression_034_last_header_value(void);
void test_regression_035_redirect_credential_strip(void);
void test_regression_036_proxy_env_opt_in(void);
void test_regression_037_http_full_response(void);
void test_regression_038_no_proxy_ipv6_cidr(void);
void test_regression_039_proxy_digest_challenge(void);

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_regression_001_assign_to_temporary);
    RUN_TEST(test_regression_002_string_embedded_nul);
    RUN_TEST(test_regression_003_huge_int_literal);
    RUN_TEST(test_regression_004_two_node_cycle_collect);
    RUN_TEST(test_regression_005_recursive_generic_expansion);
    RUN_TEST(test_regression_006_diamond_import_rename_order);
    RUN_TEST(test_regression_007_nested_generic_shift_token);
    RUN_TEST(test_regression_008_generic_iterator_writeback);
    RUN_TEST(test_regression_009_range_membership_grouping);
    RUN_TEST(test_regression_010_user_iterator_adapter);
    RUN_TEST(test_regression_011_function_field_call);
    RUN_TEST(test_regression_012_core_method_arity);
    RUN_TEST(test_regression_013_map_entries_grow);
    RUN_TEST(test_regression_014_huge_format_spec);
    RUN_TEST(test_regression_015_long_witness);
    RUN_TEST(test_regression_016_jit_entry_under_ubsan);
    RUN_TEST(test_regression_017_class_init_unnamed_param);
    RUN_TEST(test_regression_018_generator_cycle_threshold);
    RUN_TEST(test_regression_019_overwrite_cycle_edge);
    RUN_TEST(test_regression_020_copy_on_write_growth);
    RUN_TEST(test_regression_021_jit_loop_in_main);
    RUN_TEST(test_regression_022_osr_loop_in_helper);
    RUN_TEST(test_regression_023_allocation_pooling);
    RUN_TEST(test_regression_024_core_method_routing);
    RUN_TEST(test_regression_025_macro_nested_repetition);
    RUN_TEST(test_regression_026_jit_ptr_retain);
    RUN_TEST(test_regression_027_async_recv_enum_index);
    RUN_TEST(test_regression_028_async_jit_sanitizer_entry);
    RUN_TEST(test_regression_029_nested_block_comment);
    RUN_TEST(test_regression_030_quote_literal_text);
    RUN_TEST(test_regression_031_random_bytes_hex);
    RUN_TEST(test_regression_032_http_url_validation);
    RUN_TEST(test_regression_033_bounded_channel_scheduler);
    RUN_TEST(test_regression_034_last_header_value);
    RUN_TEST(test_regression_035_redirect_credential_strip);
    RUN_TEST(test_regression_036_proxy_env_opt_in);
    RUN_TEST(test_regression_037_http_full_response);
    RUN_TEST(test_regression_038_no_proxy_ipv6_cidr);
    RUN_TEST(test_regression_039_proxy_digest_challenge);
    return UNITY_END();
}
