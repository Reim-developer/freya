#include "unity.h"
#include "../test_util.h"

/* Regression: an http_version argument containing an embedded
   NUL made the request conversion pass NULL to strcmp, crashing
   the process instead of returning the invalid-text error every
   other text field produces. */

void test_regression_055_http_version_embedded_nul(void) {
    RunResult result = run_source(
        "FROM std IMPORT https\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tMATCH https::request(\"GET\", \"http://127.0.0.1/\", ARRAY END,\n"
        "\t\thttp_version: \"auto\\0\"):\n"
        "\t\tCASE Success(IMMUTABLE VALUE body):\n"
        "\t\t\tprint(\"ok\")\n"
        "\t\tEND\n"
        "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
        "\t\t\tprint(message)\n"
        "\t\tEND\n"
        "\tEND\n"
        "END FUNCTION main\n");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "http_request argument is not valid text\n",
        result.output);
}
