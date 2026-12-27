#define _POSIX_C_SOURCE 200809L

#include "unity.h"
#include "../test_util.h"
#include "vm/net.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET StallSocket;
#define STALL_INVALID_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int StallSocket;
#define STALL_INVALID_SOCKET (-1)
#endif

/* Regression: name resolution was the system resolver's and
   unbounded, so an unresponsive resolver held a request past
   its connect and total timeouts. The client engine is now
   libcurl, whose threaded resolver shares the connect
   budget; the substitute-resolver seam this regression used
   is gone with the hand-rolled client. What must still hold
   is the observable contract: connection establishment is
   bounded by the connect and total budgets and a timeout is
   Failure naming the deadline. A server that accepts and then
   never speaks stalls the TLS handshake, which is part of
   connection establishment. */
typedef struct {
    StallSocket listener;
    int port;
    int connections;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} StallServer;

static void stall_close(StallSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

static void stall_sleep_ms(int ms) {
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    struct timespec delay;
    delay.tv_sec = ms / 1000;
    delay.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&delay, NULL);
#endif
}

#if defined(_WIN32)
static DWORD WINAPI stall_server_main(LPVOID argument) {
#else
static void *stall_server_main(void *argument) {
#endif
    StallServer *server = (StallServer *)argument;
    int i;
    for (i = 0; i < server->connections; i++) {
        StallSocket client = accept(server->listener, NULL, NULL);
        if (client == STALL_INVALID_SOCKET) {
            break;
        }
        /* Hold the connection without speaking: the TLS
           handshake can never complete. The client must give
           up at its own deadline and close. */
        {
            char buffer[4096];
            (void)recv(client, buffer, (int)sizeof buffer, 0);
            stall_sleep_ms(2000);
        }
        stall_close(client);
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int stall_server_start(StallServer *server, int connections) {
    struct sockaddr_in address;
#if defined(_WIN32)
    WSADATA data;
    int length = (int)sizeof address;
    WSAStartup(MAKEWORD(2, 2), &data);
#else
    socklen_t length = (socklen_t)sizeof address;
#endif
    memset(server, 0, sizeof *server);
    server->connections = connections;
    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener == STALL_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(server->listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(server->listener, 8) != 0 ||
        getsockname(server->listener,
                    (struct sockaddr *)&address, &length) != 0) {
        stall_close(server->listener);
        return 0;
    }
    server->port = (int)ntohs(address.sin_port);
#if defined(_WIN32)
    server->thread =
        CreateThread(NULL, 0, stall_server_main, server, 0, NULL);
    return server->thread != NULL;
#else
    return pthread_create(&server->thread, NULL, stall_server_main,
                          server) == 0;
#endif
}

static void stall_server_join(StallServer *server) {
#if defined(_WIN32)
    WaitForSingleObject(server->thread, INFINITE);
    CloseHandle(server->thread);
#else
    pthread_join(server->thread, NULL);
#endif
    stall_close(server->listener);
}

void test_regression_051_dns_resolution_timeout(void) {
    StallServer server;
    char source[4096];
    RunResult result;
    int64_t started;
    int64_t elapsed;

    TEST_ASSERT_TRUE(stall_server_start(&server, 2));

    /* Connect budget expires during connection
       establishment (the stalled TLS handshake). */
    snprintf(source, sizeof source,
             "import std::https from std as https\n"
             "private function main() returns void:\n"
             "\tmatch https::request(\"GET\", "
             "\"https://127.0.0.1:%d/\", [], "
             "connect_timeout_ms: 300, "
             "read_timeout_ms: 30000):\n"
             "\t\tcase Success(body):\n"
             "\t\t\tprint(body)\n"
             "\t\tend\n"
             "\t\tcase Failure(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             server.port);
    started = freya_net_now_ms();
    result = run_source(source);
    elapsed = freya_net_now_ms() - started;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_TRUE_MESSAGE(
        strstr(result.output, "timeout exceeded") != NULL,
        result.output);
    TEST_ASSERT_TRUE_MESSAGE(
        elapsed < 3000,
        "connect budget did not bound establishment");

    /* Total deadline expires first during establishment. */
    snprintf(source, sizeof source,
             "import std::https from std as https\n"
             "private function main() returns void:\n"
             "\tmatch https::request(\"GET\", "
             "\"https://127.0.0.1:%d/\", [], "
             "connect_timeout_ms: 30000, "
             "read_timeout_ms: 30000, "
             "total_timeout_ms: 300):\n"
             "\t\tcase Success(body):\n"
             "\t\t\tprint(body)\n"
             "\t\tend\n"
             "\t\tcase Failure(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             server.port);
    started = freya_net_now_ms();
    result = run_source(source);
    elapsed = freya_net_now_ms() - started;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("total timeout exceeded\n",
                             result.output);
    TEST_ASSERT_TRUE_MESSAGE(
        elapsed < 3000,
        "total deadline did not bound establishment");

    stall_server_join(&server);
}
