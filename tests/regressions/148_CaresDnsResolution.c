#define _POSIX_C_SOURCE 200809L

#include "unity.h"
#include "../test_util.h"
#include "vm/net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET SilentSocket;
typedef HANDLE ResponderThread;
#define SILENT_INVALID_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int SilentSocket;
typedef pthread_t ResponderThread;
#define SILENT_INVALID_SOCKET (-1)
#endif

/* Regression: std/tcp name resolution ran the blocking
   system resolver on a hand-rolled helper thread and
   abandoned it at the deadline, so NSS-only names answered
   and timed-out resolutions left threads behind. DNS
   resolution is now c-ares, driven asynchronously from
   the calling thread: the deadline cancels the in-flight
   query, the hosts file and the system DNS configuration
   are c-ares inputs, and numeric literals bypass
   resolution entirely. These cases pin that boundary:
   localhost (the hosts entry every platform ships, which
   c-ares also synthesizes) connects, literals resolve
   with an already-expired deadline because they never
   touch the network, an unresolvable name is Failure
   naming the host, and a silent nameserver proves
   deadline expiry cancels the query in flight and leaves
   the resolver usable for the next call. */

static void silent_close(SilentSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

/* Binds a UDP socket that never replies: queries sent to
   it are received and dropped, so resolution can only end
   by deadline cancellation, never by an ICMP error. */
static SilentSocket silent_nameserver_start(int *port_out) {
    struct sockaddr_in address;
    SilentSocket sock;
#if defined(_WIN32)
    WSADATA data;
    int length = (int)sizeof address;
    WSAStartup(MAKEWORD(2, 2), &data);
#else
    socklen_t length = (socklen_t)sizeof address;
#endif
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == SILENT_INVALID_SOCKET) {
        return sock;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(sock, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        getsockname(sock, (struct sockaddr *)&address,
                    &length) != 0) {
        silent_close(sock);
        return SILENT_INVALID_SOCKET;
    }
    *port_out = (int)ntohs(address.sin_port);
    return sock;
}


/* A nameserver that answers NXDOMAIN to every query: the
   deterministic unresolvable-name fixture, since a
   platform resolver may wildcard-resolve even .invalid
   names. It echoes the query id and question section with
   the NXDOMAIN rcode and no answers. */
typedef struct {
    SilentSocket sock;
    volatile int stop;
    int connected;
} NxdomainServer;

#if defined(_WIN32)
static DWORD WINAPI nxdomain_main(LPVOID argument) {
#else
static void *nxdomain_main(void *argument) {
#endif
    NxdomainServer *server = (NxdomainServer *)argument;
    while (!server->stop) {
        fd_set read_set;
        struct timeval timeout;
        unsigned char query[2048];
        unsigned char reply[2048];
        struct sockaddr_in from;
        int received;
        int question_end;
        int reply_length;
#if defined(_WIN32)
        int from_length = (int)sizeof from;
#else
        socklen_t from_length = (socklen_t)sizeof from;
#endif
        FD_ZERO(&read_set);
        FD_SET(server->sock, &read_set);
        timeout.tv_sec = 0;
        timeout.tv_usec = 100000;
        if (select((int)server->sock + 1, &read_set, NULL,
                   NULL, &timeout) <= 0) {
            continue;
        }
        received = (int)recvfrom(
            server->sock, (char *)query, (int)sizeof query, 0,
            (struct sockaddr *)&from, &from_length);
        if (received < 12) {
            continue;
        }
        question_end = 12;
        while (question_end < received &&
               query[question_end] != 0) {
            question_end += query[question_end] + 1;
        }
        question_end += 5; /* root label, qtype, qclass */
        if (question_end > received) {
            continue;
        }
        /* Echo the question and answer NXDOMAIN. c-ares
           sends a DNS cookie in the EDNS additional
           section and rejects replies whose cookie option
           is not a valid client-plus-server cookie, so
           the reply carries the client cookie back with
           a server cookie appended. */
        memcpy(reply, query, (size_t)question_end);
        reply[2] = 0x81;
        reply[3] = 0x83; /* response, NXDOMAIN */
        reply[4] = 0;
        reply[5] = 1; /* one question */
        reply[6] = 0;
        reply[7] = 0; /* no answers */
        reply[8] = 0;
        reply[9] = 0;
        reply[10] = 0;
        reply[11] = 0;
        reply_length = question_end;
        if (received >= question_end + 11 &&
            query[question_end] == 0 &&
            query[question_end + 1] == 0 &&
            query[question_end + 2] == 41) {
            int option = question_end + 11;
            int options_end =
                option + ((query[question_end + 9] << 8) |
                          query[question_end + 10]);
            if (options_end > received) {
                options_end = received;
            }
            while (option + 4 <= options_end) {
                int code = (query[option] << 8) |
                           query[option + 1];
                int length = (query[option + 2] << 8) |
                             query[option + 3];
                if (code == 10 && length == 8 &&
                    option + 4 + length <= options_end) {
                    unsigned char *at = reply + reply_length;
                    int i;
                    /* OPT record: root name, type 41,
                       UDP size, TTL, rdlength 20, then
                       the cookie option. */
                    memset(at, 0, 11);
                    at[2] = 41;
                    at[3] = 0x04;
                    at[4] = 0xd0;
                    at[10] = 20;
                    at[11] = 0;
                    at[12] = 10;
                    at[13] = 0;
                    at[14] = 16;
                    memcpy(at + 15, query + option + 4, 8);
                    for (i = 0; i < 8; i++) {
                        at[23 + i] = 0x5a;
                    }
                    reply_length += 31;
                    reply[11] = 1; /* one additional */
                    break;
                }
                option += 4 + length;
            }
        }
        /* Connect before replying: the source port stays
           the nameserver port c-ares sent to, and a
           connected send also passes sandboxes that block
           unconnected UDP sends. c-ares uses one socket
           per server, so later queries share the peer. */
        if (!server->connected) {
            if (connect(server->sock,
                        (struct sockaddr *)&from,
                        from_length) != 0) {
                continue;
            }
            server->connected = 1;
        }
        send(server->sock, (char *)reply, reply_length, 0);
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int nxdomain_start(NxdomainServer *server,
                          ResponderThread *thread, int *port) {
    server->sock = silent_nameserver_start(port);
    server->stop = 0;
    server->connected = 0;
    if (server->sock == SILENT_INVALID_SOCKET) {
        return 0;
    }
#if defined(_WIN32)
    *thread = CreateThread(NULL, 0, nxdomain_main, server, 0,
                           NULL);
    return *thread != NULL;
#else
    return pthread_create(thread, NULL, nxdomain_main,
                          server) == 0;
#endif
}

static void nxdomain_stop(NxdomainServer *server,
                          ResponderThread thread) {
    server->stop = 1;
#if defined(_WIN32)
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
#else
    pthread_join(thread, NULL);
#endif
    silent_close(server->sock);
}

static void connect_echo(const char *host) {
    char source[4096];
    RunResult result;
    snprintf(source, sizeof source,
             "import std::tcp from std as tcp\n"
             "private function main() -> void:\n"
             "\tvariable listener: tcp::TcpListener = "
             "tcp::TcpListener::bind(0) otherwise error\n"
             "\tvariable port: integer = "
             "listener.local_port() otherwise error\n"
             "\tvariable handle: JoinHandle<string> = "
             "thread_spawn(anonymous function "
             "[capture listener] () -> string:\n"
             "\t\tmatch listener.accept():\n"
             "\t\t\tcase Success(stream):\n"
             "\t\t\t\tvariable text: string = "
             "stream.read(64).value_or(\"?\")\n"
             "\t\t\t\tmatch stream.write(text + \"!\"):\n"
             "\t\t\t\t\tcase Success(_):\n"
             "\t\t\t\t\tend\n"
             "\t\t\t\t\tcase Failure(message) => "
             "panic(message)\n"
             "\t\t\t\tend\n"
             "\t\t\t\tstream.close()\n"
             "\t\t\t\treturn text\n"
             "\t\t\tend\n"
             "\t\t\tcase Failure(message):\n"
             "\t\t\t\treturn message\n"
             "\t\t\tend\n"
             "\t\tend\n"
             "\tend)\n"
             "\tvariable stream: tcp::TcpStream = "
             "tcp::TcpStream::connect(\"%s\", port) "
             "otherwise error\n"
             "\tmatch stream.write(\"ping\"):\n"
             "\t\tcase Success(_):\n"
             "\t\tend\n"
             "\t\tcase Failure(message) => panic(message)\n"
             "\tend\n"
             "\tprint(stream.read(64).value_or(\"?\"))\n"
             "\tstream.close()\n"
             "\tlistener.close()\n"
             "\tmatch handle.join():\n"
             "\t\tcase Success(text):\n"
             "\t\t\tprint(text)\n"
             "\t\tend\n"
             "\t\tcase Failure(message):\n"
             "\t\t\tprint(message)\n"
             "\t\tend\n"
             "\tend\n"
             "end\n",
             host);
    result = run_source(source);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                  result.diagnostics);
    TEST_ASSERT_EQUAL_STRING("ping!\nping\n", result.output);
}

void test_regression_148_cares_dns_resolution(void) {
    const char *error = NULL;
    int64_t count = 0;
    int64_t started;
    int64_t elapsed;
    int timed_out = 0;
    int port = 0;
    char servers[64];
    SilentSocket silent;

    /* Hostname connect through the hosts entry, and the
       numeric literal connect that bypasses resolution. */
    connect_echo("localhost");
    connect_echo("127.0.0.1");

    /* Literals never touch the network or the deadline:
       even an expired deadline resolves them. */
    TEST_ASSERT_TRUE(freya_net_resolve_for_test(
        "127.0.0.1", 80, freya_net_now_ms() - 1, NULL, &count,
        &error, &timed_out));
    TEST_ASSERT_TRUE(count == 1);
    TEST_ASSERT_TRUE(freya_net_resolve_for_test(
        "::1", 80, freya_net_now_ms() - 1, NULL, &count,
        &error, &timed_out));
    TEST_ASSERT_TRUE(count == 1);

    /* A name with an expired deadline times out before
       any query is sent. */
    timed_out = 0;
    TEST_ASSERT_FALSE(freya_net_resolve_for_test(
        "localhost", 80, freya_net_now_ms() - 1, NULL, &count,
        &error, &timed_out));
    TEST_ASSERT_TRUE(timed_out);
    TEST_ASSERT_EQUAL_STRING("dns resolution timeout exceeded",
                             error);

    /* localhost resolves through c-ares with addresses. */
    TEST_ASSERT_TRUE_MESSAGE(
        freya_net_resolve_for_test(
            "localhost", 80, freya_net_now_ms() + 10000, NULL,
            &count, &error, &timed_out),
        error);
    TEST_ASSERT_TRUE(count >= 1);

    /* An unresolvable name fails naming the host, inside
       the deadline. The NXDOMAIN responder makes this
       deterministic: a platform resolver may
       wildcard-resolve even .invalid names. */
    {
        NxdomainServer nxdomain;
        ResponderThread thread;
        TEST_ASSERT_TRUE(
            nxdomain_start(&nxdomain, &thread, &port));
        snprintf(servers, sizeof servers, "127.0.0.1:%d",
                 port);
        timed_out = 0;
        started = freya_net_now_ms();
        TEST_ASSERT_FALSE(freya_net_resolve_for_test(
            "freya-cares-regression.invalid", 80,
            freya_net_now_ms() + 10000, servers, &count,
            &error, &timed_out));
        elapsed = freya_net_now_ms() - started;
        nxdomain_stop(&nxdomain, thread);
        TEST_ASSERT_FALSE_MESSAGE(timed_out, error);
        TEST_ASSERT_TRUE_MESSAGE(
            strstr(error, "cannot resolve host "
                          "'freya-cares-regression.invalid'") !=
                NULL,
            error);
        TEST_ASSERT_TRUE_MESSAGE(elapsed < 3000, error);
    }

    /* Deadline expiry cancels the in-flight query: the
       silent nameserver never answers, so only
       cancellation ends the call, at the deadline. */
    silent = silent_nameserver_start(&port);
    TEST_ASSERT_TRUE(silent != SILENT_INVALID_SOCKET);
    snprintf(servers, sizeof servers, "127.0.0.1:%d", port);
    timed_out = 0;
    started = freya_net_now_ms();
    TEST_ASSERT_FALSE(freya_net_resolve_for_test(
        "freya-cares-regression.example", 80,
        freya_net_now_ms() + 300, servers, &count, &error,
        &timed_out));
    elapsed = freya_net_now_ms() - started;
    silent_close(silent);
    TEST_ASSERT_TRUE_MESSAGE(timed_out, error);
    TEST_ASSERT_EQUAL_STRING("dns resolution timeout exceeded",
                             error);
    TEST_ASSERT_TRUE_MESSAGE(elapsed >= 200, "cancelled early");
    TEST_ASSERT_TRUE_MESSAGE(elapsed < 3000,
                             "deadline did not cancel");

    /* Cancellation leaves no abandoned state: the next
       resolution works. */
    TEST_ASSERT_TRUE_MESSAGE(
        freya_net_resolve_for_test(
            "localhost", 80, freya_net_now_ms() + 10000, NULL,
            &count, &error, &timed_out),
        error);
    TEST_ASSERT_TRUE(count >= 1);
}
