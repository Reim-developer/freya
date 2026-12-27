#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: NO_PROXY understood IPv4 CIDR entries only, so
   an IPv6 CIDR entry in the list was dead weight and could
   not bypass a proxy for an IPv6 host. The IPv6 bypass
   itself is covered against a [::1] origin in test_https;
   here the entry list mixing both families must still
   bypass for the IPv4 host it covers, and an IPv6-only list
   must not bypass an IPv4 host. */
void test_regression_038_no_proxy_ipv6_cidr(void) {
    static const struct {
        const char *no_proxy;
        const char *expected;
    } cases[] = {
        {"fd00::/8, 127.0.0.0/8", "direct\n"},
        {"[fd00::]/8", "via proxy\n"},
        {"::1/128", "via proxy\n"},
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        RegressionServer origin;
        RegressionServer proxy;
        const char *origin_responses[1];
        const char *proxy_responses[1];
        char source[4096];
        RunResult result;
        int via_proxy = strcmp(cases[i].expected, "via proxy\n") == 0;
        origin_responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n"
            "Connection: close\r\n\r\ndirect";
        proxy_responses[0] =
            "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
            "Connection: close\r\n\r\nvia proxy";
        TEST_ASSERT_TRUE(regression_server_start(
            &origin, via_proxy ? 0 : 1, origin_responses));
        TEST_ASSERT_TRUE(regression_server_start(
            &proxy, via_proxy ? 1 : 0, proxy_responses));
        snprintf(source, sizeof source,
                 "import std::env from std as env\n"
                 "import std::https from std as https\n"
                 "private function main() returns void:\n"
                 "\tenv::set(\"HTTP_PROXY\", "
                 "\"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"http_proxy\", "
                 "\"http://127.0.0.1:%d\")\n"
                 "\tenv::set(\"ALL_PROXY\", \"\")\n"
                 "\tenv::set(\"all_proxy\", \"\")\n"
                 "\tenv::set(\"NO_PROXY\", \"%s\")\n"
                 "\tenv::set(\"no_proxy\", \"%s\")\n"
                 "\tprint(https::request(\"GET\", "
                 "\"http://127.0.0.1:%d/\", [], \"\", 10, false, "
                 "\"\", \"\", \"\", \"\", true, 0, 0, 0, \"auto\", \"\", \"\", \"\", false, [])"
                 ".value_or(\"ERR\"))\n"
                 "\tenv::set(\"HTTP_PROXY\", \"\")\n"
                 "\tenv::set(\"http_proxy\", \"\")\n"
                 "\tenv::set(\"NO_PROXY\", \"\")\n"
                 "\tenv::set(\"no_proxy\", \"\")\n"
                 "end\n",
                 proxy.port, proxy.port, cases[i].no_proxy,
                 cases[i].no_proxy, origin.port);
        result = run_source(source);
        regression_server_join(&proxy);
        regression_server_join(&origin);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_EQUAL_STRING(cases[i].expected, result.output);
    }
}
