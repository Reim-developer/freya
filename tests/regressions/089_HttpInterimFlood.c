#include "unity.h"
#include "../test_util.h"
#include "http_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Regression: the framed HTTP reader skipped interim 1xx
   responses in an unbounded loop, so a peer flooding
   "100 Continue" forever held the request open without ever
   sending a final response (the read timeout only bounds
   inactivity, and a flood is activity). Interim responses
   are capped: a few 100/103 before the final response are
   ordinary, a flood is an error naming the cap, on the
   framed reader (plain-proxy NTLM legs, CONNECT probes) and
   on the whole-response reader alike. */

static char *interim_then_final(int interim_count) {
    static const char *interim =
        "HTTP/1.1 100 Continue\r\n\r\n";
    static const char *early =
        "HTTP/1.1 103 Early Hints\r\nLink: </x>; rel=preload\r\n"
        "\r\n";
    static const char *final =
        "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n"
        "Connection: close\r\n\r\ndone";
    size_t capacity = (strlen(interim) + strlen(early)) *
                          (size_t)interim_count +
                      strlen(final) + 1;
    char *response = (char *)malloc(capacity);
    int i;
    if (response == NULL) {
        return NULL;
    }
    response[0] = '\0';
    for (i = 0; i < interim_count; i++) {
        strcat(response, i % 2 == 0 ? interim : early);
    }
    strcat(response, final);
    return response;
}

static void run_case(const char *response, int framed_proxy,
                     const char *expected) {
    RegressionServer server;
    const char *responses[1];
    char source[4096];
    RunResult result;
    responses[0] = response;
    TEST_ASSERT_TRUE(regression_server_start(&server, 1, responses));
    if (framed_proxy) {
        /* A plain proxy under the NTLM opt-in reads its legs
           by framing, so this exercises the framed reader. */
        snprintf(source, sizeof source,
                 "import std::https from std as https\n"
                 "private function main() returns void:\n"
                 "\tmatch https::request(\"GET\", "
                 "\"http://example.com/\", [], "
                 "proxy_url: \"http://127.0.0.1:%d\", "
                 "proxy_username: \"Domain\\\\User\", "
                 "proxy_password: \"Password\", "
                 "allow_ntlm_proxy_auth: true):\n"
                 "\t\tcase Success(body):\n"
                 "\t\t\tprint(body)\n"
                 "\t\tend\n"
                 "\t\tcase Failure(message):\n"
                 "\t\t\tprint(message)\n"
                 "\t\tend\n"
                 "\tend\n"
                 "end\n",
                 server.port);
    } else {
        snprintf(source, sizeof source,
                 "import std::https from std as https\n"
                 "private function main() returns void:\n"
                 "\tmatch https::request(\"GET\", "
                 "\"http://127.0.0.1:%d/\", []):\n"
                 "\t\tcase Success(body):\n"
                 "\t\t\tprint(body)\n"
                 "\t\tend\n"
                 "\t\tcase Failure(message):\n"
                 "\t\t\tprint(message)\n"
                 "\t\tend\n"
                 "\tend\n"
                 "end\n",
                 server.port);
    }
    result = run_source(source);
    regression_server_join(&server);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING(expected, result.output);
}

void test_regression_089_http_interim_flood(void) {
    char *few = interim_then_final(3);
    char *flood = interim_then_final(64);
    TEST_ASSERT_NOT_NULL(few);
    TEST_ASSERT_NOT_NULL(flood);
    /* Ordinary interim responses still precede the final
       response on both readers. */
    run_case(few, 0, "done\n");
    run_case(few, 1, "done\n");
    /* A flood past the cap is an error, never the final
       response that follows it and never an open-ended
       wait for one. */
    run_case(flood, 0, "too many interim responses\n");
    run_case(flood, 1, "too many interim responses\n");
    free(few);
    free(flood);
}
