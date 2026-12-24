#define _POSIX_C_SOURCE 200809L

#include "unity.h"
#include "../test_util.h"
#include "vm/net.h"

#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

/* Regression: name resolution was the system resolver's and
   unbounded, so an unresponsive resolver held a request past
   its connect and total timeouts. Resolution now shares the
   connect budget, capped by the total deadline, and names the
   phase that timed out. The substitute resolver sleeps far
   past both budgets; the request must still return at its
   deadline with the DNS or total timeout error. */
static int slow_resolver(const char *host, const char *service,
                         const struct addrinfo *hints,
                         struct addrinfo **out) {
    (void)host;
    (void)service;
    (void)hints;
    *out = NULL;
#if defined(_WIN32)
    Sleep(5000);
#else
    {
        struct timespec delay;
        delay.tv_sec = 5;
        delay.tv_nsec = 0;
        nanosleep(&delay, NULL);
    }
#endif
    return EAI_NONAME;
}

static int64_t now_ms(void) {
    return freya_net_now_ms();
}

void test_regression_051_dns_resolution_timeout(void) {
    RunResult result;
    int64_t started;
    int64_t elapsed;
    freya_net_set_resolver(slow_resolver);

    /* Connect budget expires during resolution. */
    started = now_ms();
    result = run_source(
        "import std::https from std as https\n"
        "private function main() -> void:\n"
        "\tmatch https::request(\"GET\", "
        "\"http://slow.example/\", [], "
        "connect_timeout_ms: 300, read_timeout_ms: 300):\n"
        "\t\tOk(body):\n"
        "\t\t\tprint(body)\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n");
    elapsed = now_ms() - started;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("dns resolution timeout exceeded\n",
                             result.output);
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 3000,
                             "connect budget did not bound DNS");

    /* Total deadline expires first during resolution. */
    started = now_ms();
    result = run_source(
        "import std::https from std as https\n"
        "private function main() -> void:\n"
        "\tmatch https::request(\"GET\", "
        "\"http://slow.example/\", [], "
        "connect_timeout_ms: 30000, total_timeout_ms: 300):\n"
        "\t\tOk(body):\n"
        "\t\t\tprint(body)\n"
        "\t\tend\n"
        "\t\tErr(message):\n"
        "\t\t\tprint(message)\n"
        "\t\tend\n"
        "\tend\n"
        "end\n");
    elapsed = now_ms() - started;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("total timeout exceeded\n",
                             result.output);
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 3000,
                             "total deadline did not bound DNS");

    freya_net_set_resolver(NULL);
}
