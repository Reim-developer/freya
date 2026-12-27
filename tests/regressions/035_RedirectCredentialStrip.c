#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: redirect following must not carry credentials
   across origins. A 302 from 127.0.0.1 to localhost (a
   different origin on the same test server) strips
   Authorization and Cookie while keeping other headers.
   A self-redirect is followed by libcurl until the budget
   runs out, then reported as too many redirects. */
void test_regression_035_redirect_credential_strip(void) {
    RegressionServer server;
    const char *responses[4];
    char redirect_response[256];
    char source[4096];
    RunResult result;
    const char *second;
    responses[0] = redirect_response;
    responses[1] =
        "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n"
        "Connection: close\r\n\r\nfinal";
    responses[2] =
        "HTTP/1.1 302 Found\r\nLocation: /loop\r\n"
        "Content-Length: 0\r\nConnection: close\r\n\r\n";
    responses[3] = responses[2];
    TEST_ASSERT_TRUE(regression_server_start(&server, 4, responses));
    snprintf(redirect_response, sizeof redirect_response,
             "HTTP/1.1 302 Found\r\n"
             "Location: http://localhost:%d/final\r\n"
             "Content-Length: 0\r\nConnection: close\r\n\r\n",
             server.port);
    snprintf(source, sizeof source,
             "import std::https from std as https\n"
             "private function main() returns void:\n"
             "\tprint(https::request(\"GET\", "
             "\"http://127.0.0.1:%d/start\", "
             "[\"Authorization: Bearer secret\", "
             "\"Cookie: session=abc\", \"X-Test: yes\"], \"\", 10, "
             "false, \"\", \"\", \"\", \"\", false, 0, 0, 0, \"auto\", \"\", \"\", \"\", false, [])"
             ".value_or(\"ERR\"))\n"
             "\tmatch https::request(\"GET\", "
             "\"http://127.0.0.1:%d/loop\", [], \"\", 1, false, "
             "\"\", \"\", \"\", \"\", false, 0, 0, 0, \"auto\", \"\", \"\", \"\", false, []):\n"
             "\t\tcase Success(body):\n"
             "\t\t\tprint(\"unexpected ok\")\n"
             "\t\tend\n"
             "\t\tcase Failure(message):\n"
             "\t\t\tprint(message.contains(\"too many redirects\"))\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             server.port, server.port);
    result = run_source(source);
    regression_server_join(&server);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("final\ntrue\n", result.output);
    TEST_ASSERT_NOT_NULL(
        strstr(server.captured, "Authorization: Bearer secret"));
    second = strstr(server.captured, "=====");
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_NULL(strstr(second, "Authorization"));
    TEST_ASSERT_NULL(strstr(second, "Cookie"));
    TEST_ASSERT_NOT_NULL(strstr(second, "X-Test: yes"));
}
