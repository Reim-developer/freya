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
        "import std::https from std as https\n"
        "private asynchronous function run() returns Future<void>:\n"
        "\tvariable legacy: Result<string, string> = await "
        "https::get_asynchronous(\"http://127.0.0.1:9/hold\")\n"
        "\tprint(legacy.is_failure())\n"
        "\tvariable legacy_ca: Result<string, string> = "
        "await https::get_ca_asynchronous("
        "\"http://127.0.0.1:9/hold\", \"\")\n"
        "\tprint(legacy_ca.is_failure())\n"
        "\tvariable malformed: Result<string, string> = "
        "await https::request_asynchronous("
        "\"\", \"https://127.0.0.1:9/hold\", [])\n"
        "\tprint(malformed.is_failure())\n"
        "end\n"
        "private function main() returns void:\n"
        "\tblock_on(run())\n"
        "end\n",
        "true\ntrue\ntrue\n");
}
