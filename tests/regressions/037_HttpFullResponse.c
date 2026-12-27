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
             "IMPORT std::https FROM std AS https\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tMATCH https::request_full(\"GET\", \"http://127.0.0.1:%d/x\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END):\n"
             "\t\tCASE Success(parts):\n"
             "\t\t\tVARIABLE status: integer = parts.status\n"
             "\t\t\tVARIABLE headers: ARRAY OF string = parts.headers\n"
             "\t\t\tVARIABLE body: string = parts.body\n"
             "\t\t\tVARIABLE cookies: ARRAY OF string = parts.cookies\n"
             "\t\t\tVARIABLE version: string = parts.version\n"
             "\t\t\tprint(status)\n"
             "\t\t\tprint(len(headers))\n"
             "\t\t\tprint(headers AT 0)\n"
             "\t\t\tprint(headers AT 1)\n"
             "\t\t\tprint(body)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
             server.port);
    result = run_source(source);
    regression_server_join(&server);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(
        "404\n4\nX-Tag: one\nX-Tag: two\nmissing\n",
        result.output);
}
