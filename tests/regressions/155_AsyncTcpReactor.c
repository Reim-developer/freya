#include "../test_util.h"
#include "unity.h"
#include "vm/internal.h"

#include <time.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET RegressionSocket;
#define REGRESSION_INVALID_SOCKET INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int RegressionSocket;
#define REGRESSION_INVALID_SOCKET (-1)
#endif

static void regression_close(RegressionSocket sock) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
}

/* Regression: async TCP on the libuv reactor. std/tcp gains
   connect_async, read_async, write_async, read_bytes_async,
   write_bytes_async, and accept_async with the synchronous
   Result contract, error text, partial counts, and
   deadlines, waiting on uv_poll readiness multiplexed per
   socket instead of blocking the event loop. The phases
   pin: echo in both directions with byte forms and a
   hostname connect through c-ares; partial reads; a
   cancelled accept taking no connection (cancellation
   propagates through the awaited wrapper futures to the
   operation, which a one-level cancel left armed to steal
   the next connection); closing a stream or listener
   failing its pending operation promptly, double close a
   no-op, stale handles a Failure; full-duplex read and
   write waits on one stream with the write cancelled;
   concurrent echo clients; peer reset surfacing as a
   Failure or empty read, never a hang; deadline expiry for
   read and connect through the test seam (the documented
   budget is 30 seconds); a cancelled connect to a filled
   backlog creating no stream; spawned operations dropped
   at the outermost block_on exit; and cancel racing
   completion in a loop. */

static int64_t elapsed_ms_since(struct timespec start) {
    struct timespec now;
    timespec_get(&now, TIME_UTC);
    return (int64_t)(now.tv_sec - start.tv_sec) * 1000 +
           (now.tv_nsec - start.tv_nsec) / 1000000;
}

static void sleep_ms(int64_t ms) {
#if defined(_WIN32)
    Sleep((DWORD)ms);
#else
    struct timeval delay;
    delay.tv_sec = (time_t)(ms / 1000);
    delay.tv_usec = (suseconds_t)(ms % 1000) * 1000;
    select(0, NULL, NULL, NULL, &delay);
#endif
}

/* A raw listener with a filled backlog: connections past
   the backlog stay in progress, so a connect to it pends
   deterministically instead of completing in the kernel. */
typedef struct {
    RegressionSocket listener;
    RegressionSocket fillers[64];
    int filler_count;
    int port;
} FilledBacklog;

static int filled_backlog_start(FilledBacklog *filled) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
    int i;
    memset(filled, 0, sizeof *filled);
#if defined(_WIN32)
    {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
    }
#endif
    filled->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (filled->listener == REGRESSION_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(filled->listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(filled->listener, 1) != 0 ||
        getsockname(filled->listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        regression_close(filled->listener);
        return 0;
    }
    filled->port = (int)ntohs(address.sin_port);
    address.sin_port = htons((unsigned short)filled->port);
    for (i = 0; i < 64; i++) {
        RegressionSocket sock = socket(AF_INET, SOCK_STREAM, 0);
        if (sock == REGRESSION_INVALID_SOCKET) {
            break;
        }
#if defined(_WIN32)
        {
            u_long mode = 1;
            ioctlsocket(sock, FIONBIO, &mode);
        }
#else
        {
            int flags = fcntl(sock, F_GETFL, 0);
            fcntl(sock, F_SETFL, flags | O_NONBLOCK);
        }
#endif
        (void)connect(sock, (struct sockaddr *)&address,
                      sizeof address);
        filled->fillers[filled->filler_count++] = sock;
    }
    sleep_ms(300);
    return filled->filler_count > 0;
}

static void filled_backlog_stop(FilledBacklog *filled) {
    int i;
    for (i = 0; i < filled->filler_count; i++) {
        regression_close(filled->fillers[i]);
    }
    regression_close(filled->listener);
}

/* Accepts one connection and resets it: SO_LINGER with a
   zero timeout makes close send RST instead of FIN. */
typedef struct {
    RegressionSocket listener;
    int port;
    volatile int done;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} ResetServer;

#if defined(_WIN32)
static DWORD WINAPI reset_server_main(LPVOID argument)
#else
static void *reset_server_main(void *argument)
#endif
{
    ResetServer *server = (ResetServer *)argument;
    RegressionSocket client =
        accept(server->listener, NULL, NULL);
    /* Let the client connect land and arm its read first:
       a reset racing connection establishment can fail the
       connect instead of the read this phase pins. */
    sleep_ms(300);
    if (client != REGRESSION_INVALID_SOCKET) {
        struct linger linger;
        linger.l_onoff = 1;
        linger.l_linger = 0;
        setsockopt(client, SOL_SOCKET, SO_LINGER,
                   (const char *)&linger, sizeof linger);
        regression_close(client);
    }
    server->done = 1;
#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int reset_server_start(ResetServer *server) {
    struct sockaddr_in address;
    socklen_t address_length = sizeof address;
    memset(server, 0, sizeof *server);
#if defined(_WIN32)
    {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
    }
#endif
    server->listener = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listener == REGRESSION_INVALID_SOCKET) {
        return 0;
    }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(0x7f000001u);
    address.sin_port = 0;
    if (bind(server->listener, (struct sockaddr *)&address,
             sizeof address) != 0 ||
        listen(server->listener, 4) != 0 ||
        getsockname(server->listener,
                    (struct sockaddr *)&address,
                    &address_length) != 0) {
        regression_close(server->listener);
        return 0;
    }
    server->port = (int)ntohs(address.sin_port);
#if defined(_WIN32)
    server->thread =
        CreateThread(NULL, 0, reset_server_main, server, 0, NULL);
    return server->thread != NULL;
#else
    return pthread_create(&server->thread, NULL,
                          reset_server_main, server) == 0;
#endif
}

static void reset_server_join(ResetServer *server) {
    int waited = 0;
    while (!server->done && waited < 10000) {
        sleep_ms(10);
        waited += 10;
    }
#if defined(_WIN32)
    WaitForSingleObject(server->thread, 10000);
    CloseHandle(server->thread);
#else
    pthread_join(server->thread, NULL);
#endif
    regression_close(server->listener);
}

void test_regression_155_async_tcp_reactor(void) {
    struct timespec start;
    char source[16384];
    FilledBacklog filled;

    /* Echo, byte forms, hostname connect, partial read, and
       synchronous and async forms on one stream. */
    expect_output(
        "import std::tcp from std as tcp\n"
        "private asynchronous function echo(listener: tcp::TcpListener)"
        " returns Future<Result<void, string>>:\n"
        "\tvariable stream: tcp::TcpStream ="
        " await listener.accept_asynchronous() otherwise error\n"
        "\tvariable bytes: integer[] ="
        " await stream.read_bytes_asynchronous(64) otherwise error\n"
        "\tvariable sent: integer ="
        " await stream.write_bytes_asynchronous(bytes) otherwise error\n"
        "\tprint(sent)\n"
        "\tstream.close()\n"
        "\treturn Success()\n"
        "end\n"
        "private asynchronous function run() returns Future<Result<string, string>>:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer ="
        " listener.local_port() otherwise error\n"
        "\tvariable server: Task<Result<void, string> > ="
        " spawn(echo(listener))\n"
        "\tvariable stream: tcp::TcpStream = await"
        " tcp::TcpStream::connect_asynchronous(\"localhost\", port)"
        " otherwise error\n"
        "\tvariable sent: integer ="
        " await stream.write_asynchronous(\"ping\") otherwise error\n"
        "\tprint(sent)\n"
        "\tvariable first: string ="
        " await stream.read_asynchronous(2) otherwise error\n"
        "\tprint(first)\n"
        "\tvariable rest: string = stream.read(64)"
        " otherwise error\n"
        "\tprint(rest)\n"
        "\tstream.close()\n"
        "\tstream.close()\n"
        "\tvariable served: Result<void, string> = await server\n"
        "\tprint(served.is_success())\n"
        "\tlistener.close()\n"
        "\treturn Success(\"done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()).value_or(\"failed\"))\n"
        "end\n",
        "4\n4\npi\nng\ntrue\ndone\n");

    /* Cancelled accept takes no connection; closing a
       stream fails its pending read; stale handles fail. */
    expect_output(
        "import std::tcp from std as tcp\n"
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function accept_once(listener:"
        " tcp::TcpListener)"
        " returns Future<Result<tcp::TcpStream, string>>:\n"
        "\treturn await listener.accept_asynchronous()\n"
        "end\n"
        "private asynchronous function read_once(stream: tcp::TcpStream)"
        " returns Future<Result<string, string>>:\n"
        "\treturn await stream.read_asynchronous(64)\n"
        "end\n"
        "private asynchronous function run()"
        " returns Future<Result<string, string>>:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer ="
        " listener.local_port() otherwise error\n"
        "\tvariable pending: Task<Result<tcp::TcpStream, string>>"
        " = spawn(accept_once(listener))\n"
        "\tawait asynchronous::sleep(50)\n"
        "\tprint(pending.cancel())\n"
        "\tawait asynchronous::sleep(50)\n"
        "\tvariable server: Task<Result<tcp::TcpStream, string>>"
        " = spawn(accept_once(listener))\n"
        "\tvariable client: tcp::TcpStream = await"
        " tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)"
        " otherwise error\n"
        "\tvariable accepted: Result<tcp::TcpStream, string> ="
        " await server\n"
        "\tprint(accepted.is_success())\n"
        "\tvariable pending_read: Task<Result<string, string>> ="
        " spawn(read_once(client))\n"
        "\tawait asynchronous::sleep(50)\n"
        "\tclient.close()\n"
        "\tclient.close()\n"
        "\tvariable read_result: Result<string, string> ="
        " await pending_read\n"
        "\tprint(read_result.is_failure())\n"
        "\tvariable stale: Result<string, string> ="
        " await client.read_asynchronous(64)\n"
        "\tprint(stale.is_failure())\n"
        "\tvariable bad_count: Result<string, string> ="
        " await client.read_asynchronous(-1)\n"
        "\tprint(bad_count.is_failure())\n"
        "\tlistener.close()\n"
        "\tlistener.close()\n"
        "\treturn Success(\"done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()).value_or(\"failed\"))\n"
        "end\n",
        "true\ntrue\ntrue\ntrue\ntrue\ndone\n");

    /* Full duplex: a write waits for buffer space while a
       read waits on the same stream; the read lands, the
       write cancels, and the stream closes clean. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::tcp from std as tcp\n"
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function write_loop(stream: tcp::TcpStream,"
        " text: string) returns Future<string>:\n"
        "\tmutable variable rounds: integer = 0\n"
        "\twhile rounds < 64:\n"
        "\t\tvariable chunk: Result<integer, string> ="
        " await stream.write_asynchronous(text)\n"
        "\t\tif chunk.is_failure():\n"
        "\t\t\treturn \"fail\"\n"
        "\t\tend\n"
        "\t\trounds = rounds + 1\n"
        "\tend\n"
        "\treturn \"sent\"\n"
        "end\n"
        "private asynchronous function read_once(stream: tcp::TcpStream)"
        " returns Future<Result<string, string>>:\n"
        "\treturn await stream.read_asynchronous(64)\n"
        "end\n"
        "private asynchronous function run()"
        " returns Future<Result<string, string>>:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer ="
        " listener.local_port() otherwise error\n"
        "\tvariable client: tcp::TcpStream = await"
        " tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)"
        " otherwise error\n"
        "\tvariable accepted: tcp::TcpStream ="
        " await listener.accept_asynchronous() otherwise error\n"
        "\tmutable variable big: string = \"0123456789abcdef\"\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 20:\n"
        "\t\tbig = big + big\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tvariable pending_write: Task<string> ="
        " spawn(write_loop(client, big))\n"
        "\tvariable pending_read: Task<Result<string, string>> ="
        " spawn(read_once(client))\n"
        "\tawait asynchronous::sleep(100)\n"
        "\tprint(pending_write.is_done())\n"
        "\tprint(accepted.write(\"hello\").value_or(-1))\n"
        "\tvariable reply: Result<string, string> ="
        " await pending_read\n"
        "\tprint(reply.value_or(\"failed\"))\n"
        "\tprint(pending_write.cancel())\n"
        "\tawait asynchronous::sleep(100)\n"
        "\tprint(pending_write.is_done())\n"
        "\tclient.close()\n"
        "\taccepted.close()\n"
        "\tlistener.close()\n"
        "\treturn Success(\"done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()).value_or(\"failed\"))\n"
        "end\n",
        "false\n5\nhello\ntrue\ntrue\ndone\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 15000);

    /* Concurrent echo clients on one listener. */
    expect_output(
        "import std::tcp from std as tcp\n"
        "private asynchronous function echo_one(listener: tcp::TcpListener)"
        " returns Future<Result<void, string>>:\n"
        "\tvariable stream: tcp::TcpStream ="
        " await listener.accept_asynchronous() otherwise error\n"
        "\tvariable bytes: integer[] ="
        " await stream.read_bytes_asynchronous(64) otherwise error\n"
        "\tvariable sent: integer ="
        " await stream.write_bytes_asynchronous(bytes) otherwise error\n"
        "\tstream.close()\n"
        "\treturn Success()\n"
        "end\n"
        "private asynchronous function client_one(port: integer,"
        " value: integer) returns Future<Result<boolean, string>>:\n"
        "\tvariable stream: tcp::TcpStream = await"
        " tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)"
        " otherwise error\n"
        "\tvariable sent: integer = await"
        " stream.write_bytes_asynchronous([value, 255, 0])"
        " otherwise error\n"
        "\tvariable bytes: integer[] ="
        " await stream.read_bytes_asynchronous(64) otherwise error\n"
        "\tstream.close()\n"
        "\treturn Success(sent == 3 and bytes[0] == value"
        " and bytes[1] == 255 and bytes[2] == 0)\n"
        "end\n"
        "private asynchronous function run()"
        " returns Future<Result<integer, string>>:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer ="
        " listener.local_port() otherwise error\n"
        "\tmutable variable servers:"
        " Task<Result<void, string> >[] = []\n"
        "\tmutable variable clients:"
        " Task<Result<boolean, string> >[] = []\n"
        "\tmutable variable i: integer = 0\n"
        "\twhile i < 16:\n"
        "\t\tservers.push(spawn(echo_one(listener)))\n"
        "\t\tclients.push(spawn(client_one(port, i)))\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tmutable variable ok_count: integer = 0\n"
        "\tfor task: Task<Result<boolean, string> > in clients:\n"
        "\t\tif (await task).value_or(false):\n"
        "\t\t\tok_count = ok_count + 1\n"
        "\t\tend\n"
        "\tend\n"
        "\tfor task: Task<Result<void, string> > in servers:\n"
        "\t\tvariable served: Result<void, string> = await task\n"
        "\t\tprint(served.is_success())\n"
        "\tend\n"
        "\tlistener.close()\n"
        "\treturn Success(ok_count)\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()).value_or(-1))\n"
        "end\n",
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n"
        "true\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue\n16\n");

    /* Deadline expiry through the test seam: a read with no
       peer data times out with the documented text, and the
       stream stays usable afterwards. */
    freya_vm_tcp_async_set_timeout_for_test(200);
    timespec_get(&start, TIME_UTC);
    {
        RunResult result = run_source(
            "import std::tcp from std as tcp\n"
            "private asynchronous function run()"
            " returns Future<Result<string, string>>:\n"
            "\tvariable listener: tcp::TcpListener ="
            " tcp::TcpListener::bind(0) otherwise error\n"
            "\tvariable port: integer ="
            " listener.local_port() otherwise error\n"
            "\tvariable client: tcp::TcpStream = await"
            " tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)"
            " otherwise error\n"
            "\tvariable accepted: tcp::TcpStream ="
            " await listener.accept_asynchronous() otherwise error\n"
            "\tvariable timed: Result<string, string> ="
            " await client.read_asynchronous(64)\n"
            "\tmatch timed:\n"
            "\t\tcase Success(text):\n"
            "\t\t\tprint(\"unexpected\")\n"
            "\t\tend\n"
            "\t\tcase Failure(message):\n"
            "\t\t\tprint(message)\n"
            "\t\tend\n"
            "\tend\n"
            "\tprint(accepted.write(\"late\").value_or(-1))\n"
            "\tvariable reply: string ="
            " await client.read_asynchronous(64) otherwise error\n"
            "\tprint(reply)\n"
            "\tclient.close()\n"
            "\taccepted.close()\n"
            "\tlistener.close()\n"
            "\treturn Success(\"done\")\n"
            "end\n"
            "private function main() returns void:\n"
            "\tprint(block_on(run()).value_or(\"failed\"))\n"
            "end\n");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL(strstr(result.output, "timed out"));
        TEST_ASSERT_NOT_NULL(strstr(result.output, "late"));
        TEST_ASSERT_NOT_NULL(strstr(result.output, "done"));
    }
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
    freya_vm_tcp_async_set_timeout_for_test(0);

    /* Cancelled connect to a filled backlog, and connect
       deadline expiry against the same backlog. A platform
       whose backlog absorbs every filler completes the
       connect instead, and one that resets connections past
       a full backlog (FreeBSD) fails it immediately; every
       outcome must be clean and prompt, never a hang or a
       leaked stream. */
    TEST_ASSERT_TRUE(filled_backlog_start(&filled));
    snprintf(
        source, sizeof source,
        "import std::tcp from std as tcp\n"
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function connect_once(port: integer)"
        " returns Future<string>:\n"
        "\tvariable result: Result<tcp::TcpStream, string> ="
        " await tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)\n"
        "\tmatch result:\n"
        "\t\tcase Success(stream):\n"
        "\t\t\tstream.close()\n"
        "\t\t\treturn \"connected\"\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\treturn message\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private asynchronous function run(port: integer)"
        " returns Future<string>:\n"
        "\tvariable pending: Task<string> ="
        " spawn(connect_once(port))\n"
        "\tawait asynchronous::sleep(100)\n"
        "\tprint(pending.cancel())\n"
        "\tawait asynchronous::sleep(100)\n"
        "\tprint(pending.is_done())\n"
        "\treturn \"done\"\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run(%d)))\n"
        "end\n",
        filled.port);
    timespec_get(&start, TIME_UTC);
    {
        RunResult result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_NOT_NULL(strstr(result.output, "done"));
    }
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    freya_vm_tcp_async_set_timeout_for_test(300);
    snprintf(
        source, sizeof source,
        "import std::tcp from std as tcp\n"
        "private asynchronous function run(port: integer)"
        " returns Future<string>:\n"
        "\tvariable result: Result<tcp::TcpStream, string> ="
        " await tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)\n"
        "\tmatch result:\n"
        "\t\tcase Success(stream):\n"
        "\t\t\tstream.close()\n"
        "\t\t\treturn \"connected\"\n"
        "\t\tend\n"
        "\t\tcase Failure(message):\n"
        "\t\t\treturn message\n"
        "\t\tend\n"
        "\tend\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run(%d)))\n"
        "end\n",
        filled.port);
    timespec_get(&start, TIME_UTC);
    {
        RunResult result = run_source(source);
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                      result.diagnostics);
        TEST_ASSERT_TRUE_MESSAGE(
            strstr(result.output, "connect timeout exceeded") !=
                    NULL ||
                strstr(result.output, "connected") != NULL ||
                strstr(result.output, "connect to") != NULL,
            result.output);
    }
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
    freya_vm_tcp_async_set_timeout_for_test(0);
    filled_backlog_stop(&filled);

    /* Spawned operations pending at the outermost block_on
       exit drop with their tasks; the VM then destroys with
       no armed wait left, promptly. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::tcp from std as tcp\n"
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function accept_once(listener:"
        " tcp::TcpListener)"
        " returns Future<Result<tcp::TcpStream, string>>:\n"
        "\tdefer print(\"defer accept\")\n"
        "\treturn await listener.accept_asynchronous()\n"
        "end\n"
        "private asynchronous function quick() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(10)\n"
        "\treturn 7\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable pending: Task<Result<tcp::TcpStream, string>>"
        " = spawn(accept_once(listener))\n"
        "\tprint(block_on(quick()))\n"
        "\tprint(pending.is_done())\n"
        "\tlistener.close()\n"
        "\tprint(\"main done\")\n"
        "end\n",
        "defer accept\n7\ntrue\nmain done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    /* Peer reset: the read surfaces a Failure or an empty
       end-of-stream read depending on platform, never a
       hang and never invented data. */
    {
        ResetServer server;
        TEST_ASSERT_TRUE(reset_server_start(&server));
        snprintf(
            source, sizeof source,
            "import std::tcp from std as tcp\n"
            "import std::asynchronous from std as asynchronous\n"
            "private asynchronous function run(port: integer)"
            " returns Future<Result<string, string>>:\n"
            "\tvariable client: tcp::TcpStream = await"
            " tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)"
            " otherwise error\n"
            "\tawait asynchronous::sleep(100)\n"
            "\tvariable result: Result<string, string> ="
            " await client.read_asynchronous(64)\n"
            "\tclient.close()\n"
            "\tmatch result:\n"
            "\t\tcase Success(text):\n"
            "\t\t\tif text == \"\":\n"
            "\t\t\t\treturn Success(\"reset-empty\")\n"
            "\t\t\tend\n"
            "\t\t\treturn Success(\"reset-data\")\n"
            "\t\tend\n"
            "\t\tcase Failure(message):\n"
            "\t\t\treturn Success(\"reset-failure\")\n"
            "\t\tend\n"
            "\tend\n"
            "end\n"
            "private function main() returns void:\n"
            "\tprint(block_on(run(%d)).value_or(\"failed\"))\n"
            "end\n",
            server.port);
        timespec_get(&start, TIME_UTC);
        {
            RunResult result = run_source(source);
            TEST_ASSERT_EQUAL_INT_MESSAGE(0, result.status,
                                          result.diagnostics);
            TEST_ASSERT_TRUE_MESSAGE(
                strstr(result.output, "reset-failure") != NULL ||
                    strstr(result.output, "reset-empty") != NULL,
                result.output);
        }
        TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);
        reset_server_join(&server);
    }

    /* A spawned hostname connect dropped at block_on exit:
       resolution work is cancelled or discarded, no stream
       is created, and VM destroy does not wait on it. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::tcp from std as tcp\n"
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function connect_once(port: integer)"
        " returns Future<Result<tcp::TcpStream, string>>:\n"
        "\tdefer print(\"defer connect\")\n"
        "\treturn await tcp::TcpStream::connect_asynchronous"
        "(\"localhost\", port)\n"
        "end\n"
        "private asynchronous function quick() returns Future<integer>:\n"
        "\tawait asynchronous::sleep(10)\n"
        "\treturn 7\n"
        "end\n"
        "private function main() returns void:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer ="
        " listener.local_port() otherwise error\n"
        "\tvariable pending:"
        " Task<Result<tcp::TcpStream, string>> ="
        " spawn(connect_once(port))\n"
        "\tprint(block_on(quick()))\n"
        "\tprint(pending.is_done())\n"
        "\tlistener.close()\n"
        "\tprint(\"main done\")\n"
        "end\n",
        "defer connect\n7\ntrue\nmain done\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 10000);

    /* Cancel racing completion, in a loop: either outcome
       is clean, the stream closes, and nothing hangs. */
    timespec_get(&start, TIME_UTC);
    expect_output(
        "import std::tcp from std as tcp\n"
        "import std::asynchronous from std as asynchronous\n"
        "private asynchronous function read_once(stream: tcp::TcpStream)"
        " returns Future<Result<string, string>>:\n"
        "\treturn await stream.read_asynchronous(64)\n"
        "end\n"
        "private asynchronous function run()"
        " returns Future<Result<string, string>>:\n"
        "\tvariable listener: tcp::TcpListener ="
        " tcp::TcpListener::bind(0) otherwise error\n"
        "\tvariable port: integer ="
        " listener.local_port() otherwise error\n"
        "\tmutable variable i: integer = 0\n"
        "\tmutable variable writes: integer = 0\n"
        "\twhile i < 50:\n"
        "\t\tvariable client: tcp::TcpStream = await"
        " tcp::TcpStream::connect_asynchronous(\"127.0.0.1\", port)"
        " otherwise error\n"
        "\t\tvariable accepted: tcp::TcpStream ="
        " await listener.accept_asynchronous() otherwise error\n"
        "\t\tvariable pending: Task<Result<string, string>> ="
        " spawn(read_once(client))\n"
        "\t\twrites = writes +"
        " accepted.write(\"x\").value_or(-1)\n"
        "\t\tvariable cancelled: boolean = pending.cancel()\n"
        "\t\tawait asynchronous::sleep(1)\n"
        "\t\tclient.close()\n"
        "\t\taccepted.close()\n"
        "\t\ti = i + 1\n"
        "\tend\n"
        "\tprint(writes)\n"
        "\tlistener.close()\n"
        "\treturn Success(\"done\")\n"
        "end\n"
        "private function main() returns void:\n"
        "\tprint(block_on(run()).value_or(\"failed\"))\n"
        "end\n",
        "50\ndone\n");
    TEST_ASSERT_TRUE(elapsed_ms_since(start) < 15000);
}
