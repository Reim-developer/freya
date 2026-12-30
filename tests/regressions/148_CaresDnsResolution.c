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
   names. It speaks DNS over TCP (the seam forces it with
   ARES_FLAG_USEVC): loopback TCP is the transport every
   platform test environment passes, where UDP replies
   are not, and TCP queries carry no DNS cookie to echo.
   Each length-prefixed query gets its id and question
   echoed back with the NXDOMAIN rcode and no answers. */
#define NXDOMAIN_MAX_CLIENTS 4

typedef struct {
    SilentSocket listener;
    volatile int stop;
} NxdomainServer;

typedef struct {
    SilentSocket sock;
    unsigned char buffer[4096];
    int length;
} NxdomainClient;

static int nxdomain_send_all(SilentSocket sock,
                             const unsigned char *data,
                             int length) {
    int sent = 0;
    while (sent < length) {
        int written =
            (int)send(sock, (const char *)data + sent,
                      length - sent, 0);
        if (written <= 0) {
            return 0;
        }
        sent += written;
    }
    return 1;
}

/* Answers every complete length-prefixed query buffered
   on client, consuming it. Returns 0 when the buffered
   bytes cannot be a query. */
static int nxdomain_answer(NxdomainClient *client) {
    while (client->length >= 2) {
        int query_length =
            (client->buffer[0] << 8) | client->buffer[1];
        unsigned char *query = client->buffer + 2;
        unsigned char reply[4096];
        int question_end;
        if (query_length < 12 ||
            query_length > (int)sizeof reply - 2) {
            return 0;
        }
        if (client->length < query_length + 2) {
            return 1; /* incomplete: wait for the rest */
        }
        question_end = 12;
        while (question_end < query_length &&
               query[question_end] != 0) {
            question_end += query[question_end] + 1;
        }
        question_end += 5; /* root label, qtype, qclass */
        if (question_end > query_length) {
            return 0;
        }
        reply[0] = (unsigned char)(question_end >> 8);
        reply[1] = (unsigned char)question_end;
        memcpy(reply + 2, query, (size_t)question_end);
        reply[4] = 0x81;
        reply[5] = 0x83; /* response, NXDOMAIN */
        reply[6] = 0;
        reply[7] = 1; /* one question */
        reply[8] = 0;
        reply[9] = 0; /* no answers */
        reply[10] = 0;
        reply[11] = 0;
        reply[12] = 0;
        reply[13] = 0;
        if (!nxdomain_send_all(client->sock, reply,
                               question_end + 2)) {
            return 0;
        }
        client->length -= query_length + 2;
        memmove(client->buffer,
                client->buffer + query_length + 2,
                (size_t)client->length);
    }
    return 1;
}

#if defined(_WIN32)
static DWORD WINAPI nxdomain_main(LPVOID argument) {
#else
static void *nxdomain_main(void *argument) {
#endif
    NxdomainServer *server = (NxdomainServer *)argument;
    NxdomainClient clients[NXDOMAIN_MAX_CLIENTS];
    int client_count = 0;
    int i;
    memset(clients, 0, sizeof clients);
    while (!server->stop) {
        fd_set read_set;
        struct timeval timeout;
        int ready;
        FD_ZERO(&read_set);
        FD_SET(server->listener, &read_set);
        for (i = 0; i < client_count; i++) {
            FD_SET(clients[i].sock, &read_set);
        }
        timeout.tv_sec = 0;
        timeout.tv_usec = 100000;
        ready = select(FD_SETSIZE, &read_set, NULL, NULL,
                       &timeout);
        if (ready <= 0) {
            continue;
        }
        if (FD_ISSET(server->listener, &read_set) &&
            client_count < NXDOMAIN_MAX_CLIENTS) {
            SilentSocket accepted =
                accept(server->listener, NULL, NULL);
            if (accepted != SILENT_INVALID_SOCKET) {
                clients[client_count].sock = accepted;
                clients[client_count].length = 0;
                client_count++;
            }
        }
        for (i = 0; i < client_count; i++) {
            int received;
            if (!FD_ISSET(clients[i].sock, &read_set)) {
                continue;
            }
            received = (int)recv(
                clients[i].sock,
                (char *)clients[i].buffer + clients[i].length,
                (int)sizeof clients[i].buffer -
                    clients[i].length,
                0);
            if (received <= 0) {
                silent_close(clients[i].sock);
                client_count--;
                clients[i] = clients[client_count];
                i--;
                continue;
            }
            clients[i].length += received;
            if (!nxdomain_answer(&clients[i])) {
                silent_close(clients[i].sock);
                client_count--;
                clients[i] = clients[client_count];
                i--;
            }
        }
    }
    for (i = 0; i < client_count; i++) {
        silent_close(clients[i].sock);
    }
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int nxdomain_start(NxdomainServer *server,
                          ResponderThread *thread, int *port) {
    struct sockaddr_in address;
#if defined(_WIN32)
    WSADATA data;
    int length = (int)sizeof address;
    WSAStartup(MAKEWORD(2, 2), &data);
#else
    socklen_t length = (socklen_t)sizeof address;
#endif
    server->stop = 0;
    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener == SILENT_INVALID_SOCKET) {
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
        silent_close(server->listener);
        return 0;
    }
    *port = (int)ntohs(address.sin_port);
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
    silent_close(server->listener);
}

static void connect_echo(const char *host) {
    char source[4096];
    RunResult result;
    snprintf(source, sizeof source,
             "FROM std IMPORT tcp\n"
             "PRIVATE FUNCTION main() RETURNS IMMUTABLE VALUE void:\n"
             "\tIMMUTABLE VALUE VARIABLE listener: tcp::TcpListener = tcp::TcpListener::bind(0) OTHERWISE ERROR\n"
             "\tIMMUTABLE VALUE VARIABLE port: integer = listener.local_port() OTHERWISE ERROR\n"
             "\tIMMUTABLE VALUE VARIABLE handle: JoinHandle OF string = thread_spawn(ANONYMOUS FUNCTION CAPTURE IMMUTABLE VALUE listener () RETURNS IMMUTABLE VALUE string:\n"
             "\t\tMATCH listener.accept():\n"
             "\t\t\tCASE Success(IMMUTABLE VALUE stream):\n"
             "\t\t\t\tIMMUTABLE VALUE VARIABLE text: string = stream.read(64).value_or(\"server read failed\")\n"
             "\t\t\t\tMATCH stream.write(text + \"!\"):\n"
             "\t\t\t\t\tCASE Success(_):\n"
             "\t\t\t\t\t\tDO NOTHING\n"
             "\t\t\t\t\tEND\n"
             "\t\t\t\t\tCASE Failure(IMMUTABLE VALUE message) THEN panic(message)\n"
             "\t\t\t\tEND\n"
             "\t\t\t\tstream.close()\n"
             "\t\t\t\tRETURN text\n"
             "\t\t\tEND\n"
             "\t\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\t\tRETURN message\n"
             "\t\t\tEND\n"
             "\t\tEND\n"
             "\tEND)\n"
             "\tIMMUTABLE VALUE VARIABLE stream: tcp::TcpStream = tcp::TcpStream::connect(\"%s\", port) OTHERWISE ERROR\n"
             "\tMATCH stream.write(\"ping\"):\n"
             "\t\tCASE Success(_):\n"
             "\t\t\tDO NOTHING\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message) THEN panic(message)\n"
             "\tEND\n"
             "\tMATCH stream.read(64):\n"
             "\t\tCASE Success(IMMUTABLE VALUE text) THEN print(text)\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message) THEN print(\"client read failed: \" + message)\n"
             "\tEND\n"
             "\tstream.close()\n"
             "\tlistener.close()\n"
             "\tMATCH handle.join():\n"
             "\t\tCASE Success(IMMUTABLE VALUE text):\n"
             "\t\t\tprint(text)\n"
             "\t\tEND\n"
             "\t\tCASE Failure(IMMUTABLE VALUE message):\n"
             "\t\t\tprint(message)\n"
             "\t\tEND\n"
             "\tEND\n"
             "END FUNCTION main\n",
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
        "127.0.0.1", 80, freya_net_now_ms() - 1, NULL, 0,
        &count,
        &error, &timed_out));
    TEST_ASSERT_TRUE(count == 1);
    TEST_ASSERT_TRUE(freya_net_resolve_for_test(
        "::1", 80, freya_net_now_ms() - 1, NULL, 0, &count,
        &error, &timed_out));
    TEST_ASSERT_TRUE(count == 1);

    /* A name with an expired deadline times out before
       any query is sent. */
    timed_out = 0;
    TEST_ASSERT_FALSE(freya_net_resolve_for_test(
        "localhost", 80, freya_net_now_ms() - 1, NULL, 0,
        &count,
        &error, &timed_out));
    TEST_ASSERT_TRUE(timed_out);
    TEST_ASSERT_EQUAL_STRING("dns resolution timeout exceeded",
                             error);

    /* localhost resolves through c-ares with addresses. */
    TEST_ASSERT_TRUE_MESSAGE(
        freya_net_resolve_for_test(
            "localhost", 80, freya_net_now_ms() + 10000, NULL,
            0, &count, &error, &timed_out),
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
            freya_net_now_ms() + 10000, servers, 1, &count,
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
        freya_net_now_ms() + 300, servers, 0, &count, &error,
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
            0, &count, &error, &timed_out),
        error);
    TEST_ASSERT_TRUE(count >= 1);
}
