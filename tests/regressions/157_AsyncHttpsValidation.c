#include "../test_util.h"
#include "unity.h"

/* Regression: an async HTTPS request that fails
   validation before any transfer starts completes its
   future with the Failure and nothing else. The legacy
   get_async and get_ca_async forms reject a plain HTTP
   URL, and request_async rejects a malformed method,
   all in the first poll; the completion frees the
   operation state, so the poll must not go on to start
   a transfer from it. Before the fix the build step
   reported the completed future as ready to start and
   the poll dereferenced the freed state. */

void test_regression_157_async_https_validation(void) {
    expect_output(
        "FROM std::asynchronous IMPORT block_on_task\n"
        "FROM std IMPORT https\n"
        "PRIVATE ASYNCHRONOUS FUNCTION run() RETURNS IMMUTABLE VALUE Future OF void:\n"
        "\tIMMUTABLE VALUE VARIABLE legacy: Result OF string AND string = AWAIT https::get_asynchronous(\"http://127.0.0.1:9/hold\")\n"
        "\tprint(legacy.is_failure())\n"
        "\tIMMUTABLE VALUE VARIABLE legacy_ca: Result OF string AND string = AWAIT https::get_ca_asynchronous(\"http://127.0.0.1:9/hold\", EMPTY STRING)\n"
        "\tprint(legacy_ca.is_failure())\n"
        "\tIMMUTABLE VALUE VARIABLE malformed: Result OF string AND string = AWAIT https::request_asynchronous(EMPTY STRING, \"https://127.0.0.1:9/hold\", ARRAY END)\n"
        "\tprint(malformed.is_failure())\n"
        "END FUNCTION run\n"
        "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
        "\tblock_on_task(run())\n"
        "END FUNCTION main\n",
        "true\ntrue\ntrue\n");
}
