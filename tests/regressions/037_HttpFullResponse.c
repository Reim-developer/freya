#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: the HTTP result exposed only the body, so a
   caller could not see the status or response headers at
   all. https::request_full returns them as typed values,
   duplicates preserved, and a 404 is Success. */
void test_regression_037_http_full_response(void) {
    RegressionServer server;
    const char *responses[1];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 404 Not Found\r\nX-Tag: one\r\n"
        "X-Tag: two\r\nContent-Length: 7\r\n"
        "Connection: close\r\n\r\nmissing";
    TEST_ASSERT_TRUE(regression_server_start(&server, 1, responses));
    snprintf(source, sizeof source,
             "import std::https from std as https\n"
             "private function main() returns void:\n"
             "\tmatch https::request_full(\"GET\", "
             "\"http://127.0.0.1:%d/x\", [], \"\", 10, false, \"\", "
             "\"\", \"\", \"\", false, 0, 0, 0, \"auto\", \"\", \"\", \"\", false, []):\n"
             "\t\tcase Success(parts):\n"
             "\t\t\tvariable status: integer = parts.status\n"
             "\t\t\tvariable headers: string[] = parts.headers\n"
             "\t\t\tvariable body: string = parts.body\n"
             "\t\t\tvariable cookies: string[] = parts.cookies\n"
             "\t\t\tvariable version: string = parts.version\n"
             "\t\t\tprint(status)\n"
             "\t\t\tprint(len(headers))\n"
             "\t\t\tprint(headers[0])\n"
             "\t\t\tprint(headers[1])\n"
             "\t\t\tprint(body)\n"
             "\t\tend\n"
             "\t\tcase Failure(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             server.port);
    result = run_source(source);
    regression_server_join(&server);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "404\n4\nX-Tag: one\nX-Tag: two\nmissing\n",
        result.output);
}
