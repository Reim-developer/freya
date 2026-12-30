#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <string.h>

/* Regression: a proxy demanding Digest authentication got
   Basic credentials and then a 407 error, because Digest
   was not implemented. libcurl answers the challenge
   directly; no credential is sent preemptively. The exact
   response hash is verified in test_https. */
void test_regression_039_proxy_digest_challenge(void) {
    RegressionServer proxy;
    const char *responses[2];
    char source[4096];
    RunResult result;
    responses[0] =
        "HTTP/1.1 407 Proxy Authentication Required\r\n"
        "Proxy-Authenticate: Digest realm=\"proxy\", "
        "nonce=\"abc123\", qop=\"auth\", algorithm=MD5\r\n"
        "Content-Length: 0\r\n"
        "Proxy-Connection: close\r\n\r\n";
    responses[1] =
        "HTTP/1.1 200 OK\r\nContent-Length: 9\r\n"
        "Connection: close\r\n\r\nvia proxy";
    TEST_ASSERT_TRUE(regression_server_start(&proxy, 2, responses));
    snprintf(source, sizeof source,
             "FROM std IMPORT https\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tprint(https::request(\"GET\", \"http://example.invalid/path\", ARRAY END, EMPTY STRING, 10, FALSE, EMPTY STRING, \"http://127.0.0.1:%d\", \"alice\", \"secret\", FALSE, 0, 0, 0, \"auto\", EMPTY STRING, EMPTY STRING, EMPTY STRING, FALSE, ARRAY END).value_or(\"ERR\"))\n"
             "END FUNCTION main\n",
             proxy.port);
    result = run_source(source);
    regression_server_join(&proxy);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("via proxy\n", result.output);
    TEST_ASSERT_NOT_NULL(strstr(
        proxy.captured,
        "Proxy-Authorization: Digest username=\"alice\", "
        "realm=\"proxy\", nonce=\"abc123\", "
        "uri=\"/path\""));
}
