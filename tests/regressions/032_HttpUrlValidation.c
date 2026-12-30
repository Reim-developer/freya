#include "unity.h"
#include "../test_util.h"

/* Regression: the old http_get truncated long hosts and paths
   into fixed buffers, accepted any atoi port, and searched the
   response for the header terminator with strstr on a buffer
   that was never NUL-terminated. URLs are now parsed strictly
   and rejected as Failure values before any connection. */
void test_regression_032_http_url_validation(void) {
    RunResult result = run_source(
        "FROM std IMPORT https\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tprint(https::get_any_scheme(\"http://localhost:0/\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"http://localhost:65536/\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"http:///path\").is_failure())\n"
        "\tprint(https::get_any_scheme(\"https://[::1\").is_failure())\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("true\ntrue\ntrue\ntrue\n",
                             result.output);
}
