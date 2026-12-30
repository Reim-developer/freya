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
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/start\", ARRAY \"Authorization: Bearer secret\", \"Cookie: session=abc\", \"X-Test: yes\" END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "\tMATCH https::request(\"GET\", \"http://127.0.0.1:%d/loop\", ARRAY END, EMPTY STRING, 1, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(IMMUTABLE VALUE body):\n"
             "\t\t\tprint(\"unexpected ok\")\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(message.contains(\"too many redirects\"))\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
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
