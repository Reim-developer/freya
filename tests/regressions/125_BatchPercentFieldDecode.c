#include <stdio.h>
#include <string.h>

#include "../test_util.h"
#include "build/native_internal.h"
#include "unity.h"

/* Regression: the native batch spec decoder turned any
   %XX into strtol(hex, 16) without validating the digits,
   so "%zz" decoded to a NUL byte inserted into the field,
   truncating it for every later C consumer, and "%2g"
   decoded to byte 0x02. The daemon state codec already
   validates: a valid nonzero hex escape decodes, anything
   else stays literal. The batch decoder now does the same,
   so a corrupt or foreign spec field round-trips as the
   literal text it carried instead of silently truncating.
   The id field is echoed back manifest-escaped in the batch
   result, which is what these cases observe; the working
   directory does not exist, so no command ever runs. */

static void expect_id_round_trip(const char *id,
                                 const char *expected_prefix) {
    char spec[512];
    char error[128];
    FreyaValue args[1];
    FreyaValue result;
    snprintf(spec, sizeof spec,
             "%s\tregression125-no-such-dir\tregression125.log"
             "\tinherit\t0\topen\t.\t.\t0\t0\t1\ttrue\n",
             id);
    args[0] = freya_value_string(spec, strlen(spec));
    memset(&result, 0, sizeof result);
    TEST_ASSERT_EQUAL_INT(
        0, freya_native_host_run_batch(NULL, args, 1, &result,
                                       error, sizeof error));
    TEST_ASSERT_NOT_NULL(result.string);
    TEST_ASSERT_EQUAL_INT_MESSAGE(
        0,
        strncmp(result.string->data, expected_prefix,
                strlen(expected_prefix)),
        result.string->data);
    freya_value_release(args[0]);
    freya_value_release(result);
    remove("regression125.log");
}

void test_regression_125_batch_percent_field_decode(void) {
    /* Invalid escapes stay literal (the '%' re-escapes to
       %25 in the echoed id). */
    expect_id_round_trip("a%zzb", "a%25zzb\t");
    expect_id_round_trip("a%GGb", "a%25GGb\t");
    expect_id_round_trip("a%2xb", "a%252xb\t");
    expect_id_round_trip("a%2", "a%252\t");
    expect_id_round_trip("a%00b", "a%2500b\t");
    /* Valid escapes still decode, including ones the
       manifest encoder itself never emits. */
    expect_id_round_trip("a%20b", "a b\t");
    expect_id_round_trip("a%2Fb", "a/b\t");
    expect_id_round_trip("a%25b", "a%25b\t");
    expect_id_round_trip("a%09b", "a%09b\t");
}
