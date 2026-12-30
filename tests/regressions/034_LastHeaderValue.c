#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: the response header search stopped one byte
   before the end of the header block, truncating the value
   of whichever header came last. A trailing Content-Length
   lost its final digit, so the body lost bytes (or the
   length read as empty for a zero body and the response was
   rejected), and a trailing Location lost its final
   character, sending redirects to the wrong path. */
void test_regression_034_last_header_value(void) {
    RegressionServer server;
    const char *responses[3];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 200 OK\r\nConnection: close\r\n"
        "Content-Length: 5\r\n\r\nhello";
    responses[1] =
        "HTTP/1.1 302 Found\r\nContent-Length: 0\r\n"
        "Location: /final\r\n\r\n";
    responses[2] =
        "HTTP/1.1 200 OK\r\nConnection: close\r\n"
        "Content-Length: 5\r\n\r\nfinal";
    TEST_ASSERT_TRUE(regression_server_start(&server, 3, responses));
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::get_any_scheme(\"http://127.0.0.1:%d/a\").value_or(\"ERR\"))\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/b\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             server.port, server.port);
    result = run_source(source);
    regression_server_join(&server);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("hello\nfinal\n", result.output);
    TEST_ASSERT_NOT_NULL(strstr(server.captured, "GET /final "));
}
