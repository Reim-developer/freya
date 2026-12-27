#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: the proxy environment is ambient state, so it
   must never be consulted without the explicit use_env_proxy
   opt-in. With HTTP_PROXY set, a request without the opt-in
   connects directly; with the opt-in it goes through the
   proxy in absolute form; and NO_PROXY bypasses the
   environment-selected proxy again. Both cases of each
   variable are set because the surrounding environment may
   carry either, and all are cleared before the program
   exits. */
void test_regression_036_proxy_env_opt_in(void) {
    RegressionServer origin;
    RegressionServer proxy;
    const char *origin_responses[2];
    const char *proxy_responses[1];
    char source[4096];
    RunResult result;
    origin_responses[0] =
        "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n"
        "Connection: close\r\n\r\ndirect";
    origin_responses[1] = origin_responses[0];
    proxy_responses[0] =
        "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
        "Connection: close\r\n\r\nvia proxy";
    TEST_ASSERT_TRUE(
        regression_server_start(&origin, 2, origin_responses));
    TEST_ASSERT_TRUE(
        regression_server_start(&proxy, 1, proxy_responses));
    snprintf(source, sizeof source,
             "IMPORT std::env FROM std AS env\n"
             "IMPORT std::https FROM std AS https\n"
             "PRIVATE FUNCTION main() RETURNS void:\n"
             "\tenv::set(\"HTTP_PROXY\", \"http://127.0.0.1:%d\")\n"
             "\tenv::set(\"http_proxy\", \"http://127.0.0.1:%d\")\n"
             "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
             "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "\tenv::set(\"NO_PROXY\", \"127.0.0.1\")\n"
             "\tenv::set(\"no_proxy\", \"127.0.0.1\")\n"
             "\tprint(https::request(\"GET\", \"http://127.0.0.1:%d/\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, EMPTY STRING, EMPTY STRING, EMPTY STRING, TRUE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "\tenv::set(\"HTTP_PROXY\", EMPTY STRING)\n"
             "\tenv::set(\"http_proxy\", EMPTY STRING)\n"
             "\tenv::set(\"NO_PROXY\", EMPTY STRING)\n"
             "\tenv::set(\"no_proxy\", EMPTY STRING)\n"
             "END FUNCTION main\n",
             proxy.port, proxy.port, origin.port, origin.port,
             origin.port);
    result = run_source(source);
    regression_server_join(&origin);
    regression_server_join(&proxy);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("direct\nvia proxy\ndirect\n",
                             result.output);
    /* The proxied request is absolute-form; the direct ones
       are origin-form. */
    TEST_ASSERT_NOT_NULL(strstr(proxy.captured, "GET http://"));
    TEST_ASSERT_NULL(strstr(origin.captured, "GET http://"));
}
