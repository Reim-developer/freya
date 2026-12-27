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
             "import std::https from std as https\n"
             "private function main() returns void:\n"
             "\tmatch https::request_full(\"GET\", "
             "\"http://127.0.0.1:%d/start\", [], \"\", 10, false, "
             "\"\", \"\", \"\", \"\", false, 0, 0, 0, \"auto\", \"\", "
             "\"\", \"\", true, []):\n"
             "\t\tcase Success(parts):\n"
             "\t\t\tvariable status: integer = parts.status\n"
             "\t\t\tvariable headers: string[] = parts.headers\n"
             "\t\t\tvariable body: string = parts.body\n"
             "\t\t\tvariable cookies: string[] = parts.cookies\n"
             "\t\t\tvariable version: string = parts.version\n"
             "\t\t\tprint(body)\n"
             "\t\t\tprint(cookies[0])\n"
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
    TEST_ASSERT_NOT_NULL(
        strstr(server.captured, "Cookie: session=abc"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "ok\n"));
    TEST_ASSERT_NOT_NULL(strstr(result.output, "session=abc"));
}
