#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: the HTTP client had no cookie support at all,
   so a session flow (Set-Cookie on a redirect, Cookie on the
   next hop) could not be expressed. The jar is explicit
   opt-in: entries go in, the updated jar comes back in the
   full response, and nothing persists implicitly. */
void test_regression_044_cookie_jar_opt_in(void) {
    RegressionServer server;
    const char *responses[2];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 302 Found\r\nLocation: /next\r\n"
        "Set-Cookie: session=abc; Path=/\r\n"
        "Content-Length: 0\r\nConnection: close\r\n\r\n";
    responses[1] =
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n"
        "Connection: close\r\n\r\nok";
    TEST_ASSERT_TRUE(regression_server_start(&server, 2, responses));
    snprintf(source, sizeof source,
             "IMPORT std::https FROM std AS https\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tMATCH https::request_full(\"GET\", \"http://127.0.0.1:%d/start\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, ARRAY END):\n"
             "\t\tCASE Success(parts):\n"
             "\t\t\tVARIABLE status: integer = parts.status\n"
             "\t\t\tVARIABLE headers: ARRAY OF string = parts.headers\n"
             "\t\t\tVARIABLE body: string = parts.body\n"
             "\t\t\tVARIABLE cookies: ARRAY OF string = parts.cookies\n"
             "\t\t\tVARIABLE version: string = parts.version\n"
             "\t\t\tprint(body)\n"
             "\t\t\tprint(cookies AT 0)\n"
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
    TEST_ASSERT_NOT_NULL(
        strstr(server.captured, "Cookie: session=abc"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "ok\n"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "session=abc"));
}
