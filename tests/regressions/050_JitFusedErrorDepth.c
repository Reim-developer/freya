#include "unity.h"
#include "../test_util.h"
#include "freya/value.h"

#include <string.h>

/* Regression: the general JIT constant and local-update fusions
   reported an owned operand depth one slot past the slots they
   had materialized on their overflow error exits. The frame
   wrapper then released that extra slot, whose contents were
   uninitialized heap in a generator pull buffer (or a stale
   value in a pooled frame buffer). When the recycled bytes
   formed a heap kind with a dead pointer, the release
   dereferenced it: the intermittent macOS x86-64
   test_generators segfault. Both fused shapes must report the
   overflow with the exact owned top and leak nothing. */
void test_regression_050_jit_fused_error_depth(void) {
    size_t baseline = freya_runtime_live_objects();
    RunResult result = run_source_options(
        "PRIVATE GENERATOR FUNCTION bad() RETURNS IMMUTABLE VALUE Iterator OF integer:\n"
        "\tYIELD 1\n"
        "\tMUTABLE VALUE VARIABLE big: integer = 9223372036854775807\n"
        "\tYIELD big + 1\n"
        "END FUNCTION bad\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tFOR IMMUTABLE VALUE x: integer IN bad():\n"
        "\t\tprint(x)\n"
        "\tEND\n"
        "END FUNCTION main\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("1\n", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "integer overflow"),
        result.diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked after fused generator overflow");

    /* The local-update fusion in an ordinary general function:
       big += 1 updates the local in place and never pushes an
       operand slot. */
    baseline = freya_runtime_live_objects();
    result = run_source_options(
        "PRIVATE FUNCTION boom() RETURNS IMMUTABLE VALUE integer:\n"
        "\tIMMUTABLE VALUE VARIABLE held: string = \"x\" + \"y\"\n"
        "\tMUTABLE VALUE VARIABLE big: integer = 9223372036854775807\n"
        "\tprint(len(held))\n"
        "\tBIND big + 1 TO big\n"
        "\tRETURN big\n"
        "END FUNCTION boom\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(boom())\n"
        "END FUNCTION main\n",
        1, 1);
    TEST_ASSERT_EQUAL_INT(1, result.status);
    TEST_ASSERT_EQUAL_STRING("2\n", result.output);
    TEST_ASSERT_NOT_NULL_MESSAGE(
        strstr(result.diagnostics, "integer overflow"),
        result.diagnostics);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(
        baseline, freya_runtime_live_objects(),
        "heap objects leaked after fused local-update overflow");
}
